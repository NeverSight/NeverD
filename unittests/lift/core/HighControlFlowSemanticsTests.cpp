#include "../../../lib/ir/high/lower/CompareTreeSwitch.h"
#include "../../../lib/ir/high/lower/VariadicStackArguments.h"
#include "../../../lib/ir/high/pass/HighDCEDetail.h"
#include "../../../lib/ir/high/structure/HighCFSimplifyDetail.h"
#include "../../../lib/ir/high/structure/HighSourceRegions.h"
#include "../../../lib/ir/high/structure/X86/X86RegistrationDisplay.h"
#include "gtest/gtest.h"

#include "neverd/backend/c/HighC/HighCEmitter.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceCallABI.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/high/HighSourceFlow.h"
#include "neverd/ir/high/MedToHigh.h"
#include "neverd/lift/X86/X86Regs.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/support/Parallel.h"
#include "neverd/support/StackSizeMain.h"

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FileUtilities.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/raw_ostream.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <tuple>

namespace neverd {
void detectAndConvertLoops(HighFunc &, const std::unordered_map<va_t, int> &,
                           const MedFunc &, bool);
void inlineSingleDefSingleUse(std::vector<HighStmt> &);
bool inlineSingleDefs(std::vector<HighStmt> &, const VarKeyMap<ExprPtr> &);
void filterStableCopyCandidates(const std::vector<HighStmt> &,
                                VarKeyMap<ExprPtr> &);
void foldCopyChains(HighFunc &);
void foldMultiUseCopies(std::vector<HighStmt> &);
void resolveRegAliases(std::vector<HighStmt> &);
bool simplifyAllExprs(std::vector<HighStmt> &);
void cleanupGuardBeforeSwitch(HighFunc &);
void eliminateGotoToLoop(std::vector<HighStmt> &);
void eliminateRegAliasCopies(HighFunc &);
void elimConsecutiveDeadStores(std::vector<HighStmt> &);
void postRenameCleanup(std::vector<HighStmt> &);
void renameVars(std::vector<HighStmt> &);
void eliminateUnusedValues(std::vector<HighStmt> &);
void eliminateUnusedValues(HighFunc &);
void narrowUnreadRegisterBytes(HighFunc &, Arch Architecture);
} // namespace neverd
using namespace neverd;

TEST(HighControlFlowSemantics, Win64SourceCallsKeepTheirDeclaredCarrierWidths) {
  // A whole-register scan sees RCX after a write to ECX. The source binding
  // reads only the bytes its declaration names, including narrow fixed
  // parameters. Replacing that operand with the whole scan loses its ABI.
  for (const auto Kind :
       {SourceCallTypeHint::Kind::Analyst, SourceCallTypeHint::Kind::Native})
    for (uint16_t Bytes : {1, 2, 4, 8}) {
      SCOPED_TRACE(static_cast<int>(Kind));
      SCOPED_TRACE(Bytes);
      const auto &TRI = getTargetRegInfo(Arch::X64);
      const uint64_t RCX =
          TRI.integerArgumentLayout(BinaryFormat::COFF).Registers[0];
      MedVar Whole;
      Whole.Kind = MedVar::Reg;
      Whole.TheArch = Arch::X64;
      Whole.Id = 1;
      Whole.RegOff = RCX;
      Whole.Size = 8;
      Whole.SSAVer = 1;
      MedVar Narrow = Whole;
      Narrow.Id = 2;
      Narrow.Size = Bytes;
      MedVar Result = Whole;
      Result.Id = 3;
      Result.RegOff = TRI.IntReturnReg;

      auto Hint = std::make_shared<SourceCallTypeHint>();
      Hint->CallKind = SourceCallTypeHint::Kind::Analyst;
      Hint->TargetAddress = 0x2000;
      Hint->AnalystSite =
          SourceCallOccurrenceKey{0x1008, 2, NdOp::CALL, 0x2000};
      Hint->Signature.ReturnType = NdType::makeInt(8);
      Hint->Signature.Parameters = {{"value", NdType::makeInt(Bytes)}};
      std::string Diagnostic;
      ASSERT_TRUE(assignAnalystCallABI(*Hint, Arch::X64, BinaryFormat::COFF,
                                       Diagnostic))
          << Diagnostic;
      Hint->CallKind = Kind;

      auto Op = [](NdOp Code, va_t Address, MedVar Output,
                   std::initializer_list<MedVar> Inputs) {
        MedOp O;
        O.Opcode = Code;
        O.Addr = Address;
        O.Output = Output;
        for (const auto &Input : Inputs)
          O.addInput(Input);
        return O;
      };
      const auto Value = MedVar::makeConst(7, 8);
      MedBlock Block;
      Block.Id = 0;
      Block.StartAddr = 0x1000;
      Block.EndAddr = 0x1010;
      Block.Ops = {
          Op(NdOp::COPY, 0x1000, Whole, {Value}),
          Op(NdOp::SUBBYTES, 0x1004, Narrow, {Value, MedVar::makeConst(0, 4)}),
          Op(NdOp::CALL, 0x1008, Result,
             {MedVar::makeConst(0x2000, 8), Narrow}),
          Op(NdOp::RETURN, 0x100c, {}, {Result})};
      Block.Ops[1].OriginSeq = -1;
      Block.Ops[2].SourceCallHint = Hint;
      MedFunc Med;
      Med.Entry = Block.StartAddr;
      Med.Name = "typed_win64_call";
      Med.ReturnType = Hint->Signature.ReturnType;
      Med.Blocks = {Block};
      BinaryImage Image;
      Image.Arch = Arch::X64;
      Image.Format = BinaryFormat::COFF;
      MedToHighConverter Converter;
      Converter.setBinaryImage(&Image);
      const auto High = Converter.convert(Med, Arch::X64);
      unsigned Calls = 0;
      walkStmts(High.Body, [&](const HighStmt &Statement) {
        forEachExpr(Statement, [&](const ExprPtr &Expression) {
          if (!Expression || Expression->Kind != ExprKind::Call ||
              Expression->CallAddr != Hint->TargetAddress)
            return;
          ++Calls;
          ASSERT_EQ(Expression->Operands.size(), 1u);
          ASSERT_TRUE(Expression->Operands[0]->Type);
          EXPECT_EQ(Expression->Operands[0]->Type->Size, Bytes);
        });
      });
      EXPECT_EQ(Calls, 1u);
    }
}

TEST(HighControlFlowSemantics, CalleeNameSnapshotKeepsLookupPrecedence) {
  BinaryImage Img;
  Img.Imports.push_back({"", "import_name", 0, 0x1000});
  Img.Imports.push_back({"", "sub_ignored", 0, 0x6000});
  Img.Exports.push_back({"export_name", 0, 0x3000});
  Img.Exports.push_back({"export_after_synthetic_import", 0, 0x6000});
  Img.Exports.push_back({"sub_7000", 0, 0x7000});
  Img.Exports.push_back({"", 0, 0x8000});
  Img.Exports.push_back({"ignored_later_export", 0, 0x8000});
  Img.Symbols.push_back({"symbol_behind_export", 0x3000});
  Img.Symbols.push_back({"symbol_name", 0x4000});
  Img.Symbols.push_back({"symbol_behind_synthetic", 0x7000});
  Img.Symbols.push_back({"symbol_after_empty_export", 0x8000});
  std::map<va_t, std::string> FunctionNames = {{0x1000, "sub_1000"},
                                               {0x2000, "declared_name"},
                                               {0x3000, "sub_3000"},
                                               {0x5000, "sub_5000"}};
  std::set<va_t> Targets = {0,      0x1000, 0x2000, 0x3000, 0x4000,
                            0x5000, 0x6000, 0x7000, 0x8000};

  MedToHighConverter Resolver;
  Resolver.setBinaryImage(&Img);
  Resolver.setFuncNames(&FunctionNames);
  std::map<va_t, std::string> Snapshot;
  Resolver.resolveCalleeNames(Targets, Snapshot);
  EXPECT_EQ(Snapshot.at(0), "sub_0");
  EXPECT_EQ(Snapshot.at(0x1000), "import_name");
  EXPECT_EQ(Snapshot.at(0x2000), "declared_name");
  EXPECT_EQ(Snapshot.at(0x3000), "export_name");
  EXPECT_EQ(Snapshot.at(0x4000), "symbol_name");
  EXPECT_EQ(Snapshot.at(0x5000), "sub_5000");
  EXPECT_EQ(Snapshot.at(0x6000), "export_after_synthetic_import");
  EXPECT_EQ(Snapshot.at(0x7000), "sub_7000");
  EXPECT_EQ(Snapshot.at(0x8000), "symbol_after_empty_export");

  MedToHighConverter Cached;
  Cached.setBinaryImage(&Img);
  Cached.setFuncNames(&FunctionNames);
  Cached.setResolvedCalleeNames(&Snapshot);
  Img.Imports[0].Name = "changed_import";
  Img.Symbols[1].Name = "changed_symbol";
  std::map<va_t, std::string> Reused;
  Cached.resolveCalleeNames({0x1000, 0x4000}, Reused);
  EXPECT_EQ(Reused.at(0x1000), "import_name");
  EXPECT_EQ(Reused.at(0x4000), "symbol_name");
}

namespace {
ExprPtr local(int Id) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = Id;
  V.Size = 8;
  return HighExpr::makeVar(V);
}
HighStmt assign(va_t Address, int Id, uint64_t Value) {
  HighStmt S;
  S.Kind = StmtKind::Assign;
  S.Addr = Address;
  S.Dst = local(Id);
  S.Val = HighExpr::makeConst(Value, 8);
  return S;
}
HighStmt jump(va_t Address, va_t Target) {
  HighStmt S;
  S.Kind = StmtKind::Goto;
  S.Addr = Address;
  S.GotoTarget = Target;
  return S;
}
HighStmt conditional(va_t Address, va_t Target) {
  HighStmt S;
  S.Kind = StmtKind::If;
  S.Addr = Address;
  S.Cond = local(0);
  S.Body = {jump(Address, Target)};
  return S;
}
HighStmt result(va_t Address, ExprPtr Value) {
  HighStmt S;
  S.Kind = StmtKind::Return;
  S.Addr = Address;
  S.RetVal = std::move(Value);
  return S;
}

// An independent bounded interpreter checks observable branch results,
// including a missing shared return. It does not prescribe an attractive output
// shape.
std::optional<uint64_t> execute(const HighFunc &F, uint64_t Condition,
                                bool RequireExactTargets = false) {
  std::map<VarKey, uint64_t> Values{{{0, 0}, Condition}, {{0, -1}, Condition}};
  std::map<uint64_t, uint64_t> Memory;
  std::function<uint64_t(const ExprPtr &)> Value = [&](const ExprPtr &E) {
    if (E->Kind == ExprKind::Const)
      return E->ConstVal;
    if (E->Kind == ExprKind::Var) {
      auto I = Values.find(varKey(E->Var));
      if (I == Values.end()) {
        if (E->Var.Kind == MedVar::Reg &&
            getTargetRegInfo(E->Var.TheArch).isFrameReg(E->Var.RegOff))
          return UINT64_C(0x8000);

        std::string Description = "undefined " + E->str() + " identity " +
                                  std::to_string(E->Var.Id) + ":" +
                                  std::to_string(E->Var.SSAVer) + "\n";
        for (const auto &S : F.Body)
          Description += S.str() + "\n";
        throw std::runtime_error(Description);
      }
      return I->second;
    }
    if (E->Kind == ExprKind::Load)
      return Memory.at(Value(E->Operands.at(0)));
    // A record of up to eight bytes holds its fields in its value's bytes.
    if (E->Kind == ExprKind::Field) {
      const auto &Record = E->Operands.at(0);
      const auto &Layout = Record->Type;
      return llvm::APInt(Layout->Size * 8, Value(Record))
          .lshr(Layout->FieldOffsets.at(E->ConstVal) * 8)
          .zextOrTrunc(E->Type->Size * 8)
          .getZExtValue();
    }
    if (E->Kind == ExprKind::Cast)
      return Value(E->Operands.at(0));
    if (E->Kind == ExprKind::Call && E->CallTarget == "observe")
      return Memory.at(Value(E->Operands.at(1)));
    if (E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT)
      return uint64_t(!Value(E->Operands.at(0)));
    if (E->Kind == ExprKind::UnaryOp &&
        (E->Op == NdOp::INT_ZEXT || E->Op == NdOp::INT_SEXT)) {
      auto Input = E->Operands[0];
      const llvm::APInt V(Input->Type->Size * 8, Value(Input));
      const unsigned OutputBits = E->Type->Size * 8;
      return (E->Op == NdOp::INT_SEXT ? V.sextOrTrunc(OutputBits)
                                      : V.zextOrTrunc(OutputBits))
          .getZExtValue();
    }
    if (E->Kind == ExprKind::BinOp && E->Op == NdOp::SELECT &&
        E->Operands.size() == 3)
      return Value(E->Operands[0]) ? Value(E->Operands[1])
                                   : Value(E->Operands[2]);
    if (E->Kind == ExprKind::BinOp && E->Operands.size() == 2) {
      if (E->Op == NdOp::BOOL_AND)
        return uint64_t(Value(E->Operands[0]) && Value(E->Operands[1]));
      if (E->Op == NdOp::BOOL_OR)
        return uint64_t(Value(E->Operands[0]) || Value(E->Operands[1]));
      auto A = Value(E->Operands[0]), B = Value(E->Operands[1]);
      switch (E->Op) {
      case NdOp::INT_ADD:
        return A + B;
      case NdOp::INT_SUB:
        return A - B;
      case NdOp::INT_MULT:
        return A * B;
      case NdOp::INT_AND:
        return A & B;
      case NdOp::INT_OR:
        return A | B;
      case NdOp::INT_XOR:
        return A ^ B;
      case NdOp::INT_RIGHT:
        return llvm::APInt(E->Operands[0]->Type->Size * 8, A)
            .lshr(B)
            .getZExtValue();
      case NdOp::INT_ASHR:
        return llvm::APInt(E->Operands[0]->Type->Size * 8, A)
            .ashr(B)
            .getZExtValue();
      case NdOp::INT_EQUAL:
        return uint64_t(A == B);
      case NdOp::INT_NOTEQUAL:
        return uint64_t(A != B);
      case NdOp::INT_LESS:
        return uint64_t(A < B);
      case NdOp::INT_LESSEQUAL:
        return uint64_t(A <= B);
      case NdOp::INT_SLESS:
        return uint64_t(static_cast<int64_t>(A) < static_cast<int64_t>(B));
      case NdOp::INT_SLESSEQUAL:
        return uint64_t(static_cast<int64_t>(A) <= static_cast<int64_t>(B));
      case NdOp::SUBBYTES:
        return llvm::APInt(E->Operands[0]->Type->Size * 8, A)
            .lshr(B * 8)
            .zextOrTrunc(E->Type->Size * 8)
            .getZExtValue();
      case NdOp::CONCAT:
        return llvm::APInt(E->Operands[0]->Type->Size * 8, A)
            .concat(llvm::APInt(E->Operands[1]->Type->Size * 8, B))
            .getZExtValue();
      default:
        break;
      }
    }
    throw std::runtime_error("unsupported expression in control-flow oracle: " +
                             E->str());
  };
  struct Flow {
    std::optional<uint64_t> Return;
    va_t Target = 0;
    bool Break = false;
    bool Continue = false;
  };
  unsigned Budget = 10000;
  std::function<Flow(const std::vector<HighStmt> &)> Run =
      [&](const auto &Body) -> Flow {
    for (const auto &S : Body) {
      if (!Budget--)
        throw std::runtime_error(
            "control-flow oracle exceeded its instruction budget");
      if (S.Kind == StmtKind::Break)
        return {{}, 0, true, false};
      if (S.Kind == StmtKind::Continue)
        return {{}, 0, false, true};
      if (S.Kind == StmtKind::Return)
        return {Value(S.RetVal), 0};
      if (S.Kind == StmtKind::Goto)
        return {{}, S.GotoTarget};
      if (S.Kind == StmtKind::Store)
        Memory[Value(S.StoreAddr)] = Value(S.StoreVal);
      if (S.Kind == StmtKind::Call)
        (void)Value(S.CallExpr);
      if (S.Kind == StmtKind::Assign && S.Dst->Kind == ExprKind::Load)
        Memory[Value(S.Dst->Operands.at(0))] = Value(S.Val);
      else if (S.Kind == StmtKind::Assign)
        Values[varKey(S.Dst->Var)] = Value(S.Val);
      // No test statement raises an exception: a __try runs its body.
      if (S.Kind == StmtKind::Block || S.Kind == StmtKind::SEHTry) {
        auto R = Run(S.Body);
        if (R.Return || R.Target || R.Break || R.Continue)
          return R;
      }
      if (S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse) {
        auto R = Run(Value(S.Cond) ? S.Body : S.ElseBody);
        if (R.Return || R.Target || R.Break || R.Continue)
          return R;
      }
      if (S.Kind == StmtKind::Switch) {
        const auto Selector = Value(S.SwitchExpr);
        const std::vector<HighStmt> *Selected = &S.DefaultBody;
        for (size_t I = 0; I < S.Cases.size(); ++I)
          if (S.Cases[I].Value == Selector) {
            // `case A: case B: body` shares the next non-empty body.
            size_t J = I;
            while (J + 1 < S.Cases.size() && S.Cases[J].FallsThrough)
              ++J;
            Selected = &S.Cases[J].Body;
            break;
          }
        auto R = Run(*Selected);
        if (R.Return || R.Target || R.Continue)
          return R;
      }
      if (S.Kind == StmtKind::While) {
        // `while (1)` has no condition expression.
        while (!S.Cond || Value(S.Cond)) {
          if (!Budget--)
            throw std::runtime_error(
                "control-flow oracle exceeded its loop budget");
          auto R = Run(S.Body);
          if (R.Return || R.Target)
            return R;
          if (R.Break)
            break;
        }
      }
      if (S.Kind == StmtKind::DoWhile) {
        // The body runs before the first test; `continue` goes to the test.
        do {
          if (!Budget--)
            throw std::runtime_error(
                "control-flow oracle exceeded its loop budget");
          auto R = Run(S.Body);
          if (R.Return || R.Target)
            return R;
          if (R.Break)
            break;
        } while (!S.Cond || Value(S.Cond));
      }
      if (S.Kind == StmtKind::ExprStmt && S.Val)
        (void)Value(S.Val);
      switch (S.Kind) {
      case StmtKind::Assign:
      case StmtKind::ExprStmt:
      case StmtKind::If:
      case StmtKind::IfElse:
      case StmtKind::While:
      case StmtKind::DoWhile:
      case StmtKind::Switch:
      case StmtKind::Return:
      case StmtKind::Goto:
      case StmtKind::Block:
      case StmtKind::Store:
      case StmtKind::Call:
      case StmtKind::Nop:
      case StmtKind::Break:
      case StmtKind::Continue:
      case StmtKind::SEHTry:
        break;
      default:
        // A statement the oracle cannot run must not pass as a no-op.
        throw std::runtime_error(
            "control-flow oracle cannot run this statement kind");
      }
    }
    return {};
  };
  size_t Position = 0;
  for (unsigned Steps = 0; Steps != 10000 && Position < F.Body.size();
       ++Steps) {
    auto R = Run({F.Body[Position]});
    if (R.Return)
      return R.Return;
    if (!R.Target) {
      ++Position;
      continue;
    }
    auto I = std::find_if(F.Body.begin(), F.Body.end(),
                          [&](const auto &S) { return S.Addr == R.Target; });
    // Handwritten pass inputs can identify a removed instruction inside an
    // address range. Complete lowering must instead preserve an exact entry,
    // including when blocks are emitted in a different physical order.
    if (I == F.Body.end() && !RequireExactTargets)
      I = std::find_if(F.Body.begin(), F.Body.end(),
                       [&](const auto &S) { return S.Addr >= R.Target; });
    if (I == F.Body.end())
      return {};
    Position = I - F.Body.begin();
  }
  return {};
}

TEST(HighControlFlowSemantics, DeepReturnGuardsTestOnlyTheirOwnPrefix) {
  // Each failed guard returns the last completed step. Do not hoist a
  // later condition, lose an assignment, or introduce a new label.
  HighStmt Step;
  for (unsigned I = 5; I; --I) {
    HighStmt Guard;
    Guard.Kind = StmtKind::If;
    Guard.Addr = 0x100 + I * 8;
    Guard.Cond = HighExpr::makeBinop(NdOp::INT_AND, local(0),
                                     HighExpr::makeConst(1U << (I - 1), 8));
    Guard.Body.push_back(assign(Guard.Addr + 4, 1, I));
    if (I != 5)
      Guard.Body.push_back(std::move(Step));
    Step = std::move(Guard);
  }
  HighFunc F;
  F.Body = {assign(0x100, 1, 0), Step, result(0x180, local(1))};
  const auto Before = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_TRUE(gotoTargets(F.Body).empty());
  unsigned Early = 0;
  for (const auto &S : F.Body) {
    if (S.Kind != StmtKind::If)
      continue;
    ASSERT_EQ(S.Body.size(), 1u);
    ASSERT_EQ(S.Body[0].Kind, StmtKind::Return);
    EXPECT_EQ(S.Body[0].sourceAddress(), 0x180u);
    EXPECT_NE(S.Body[0].Addr, 0x180u);
    ++Early;
  }
  EXPECT_EQ(Early, 5u);
  for (unsigned I = 0; I < 32; ++I)
    EXPECT_EQ(execute(F, I), execute(Before, I)) << I;
  EXPECT_FALSE(recoverHighSourceRegions(F));

  // The continuing side can be the else arm. A removed statement
  // can still anchor the original empty arm or the common epilogue.
  F = Before;
  for (auto *Guard = &F.Body[1]; Guard->Kind == StmtKind::If;
       Guard = &Guard->ElseBody.back()) {
    Guard->Kind = StmtKind::IfElse;
    Guard->Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Guard->Cond);
    Guard->ElseBody.swap(Guard->Body);
    Guard->Body.emplace_back().Kind = StmtKind::Nop;
  }
  HighStmt Anchor;
  Anchor.Kind = StmtKind::Block;
  Anchor.Addr = 0x17c;
  F.Body.insert(F.Body.end() - 1, Anchor);
  ASSERT_TRUE(recoverHighSourceRegions(F));
  ASSERT_GE(F.Body.size(), 2u);
  EXPECT_EQ(F.Body[F.Body.size() - 2].Addr, Anchor.Addr);
  for (unsigned I = 0; I < 32; ++I)
    EXPECT_EQ(execute(F, I), execute(Before, I)) << I;

  F = Before;
  F.Body.back().RetVal =
      HighExpr::makeLoad(local(1), NdType::makeInt(8, false));
  EXPECT_FALSE(recoverHighSourceRegions(F));
}

TEST(HighControlFlowSemantics, EarlyErrorCopyCanCloseAReturnGuard) {
  // Stop at the first failed step. One failure overwrites the result;
  // the other failed steps leave the previous result untouched.
  auto Make = [](bool Flip) {
    HighStmt Step;
    for (unsigned I = 6; I; --I) {
      HighStmt Test;
      Test.Kind = StmtKind::IfElse;
      Test.Addr = 0x100 + I * 16;
      Test.Cond = HighExpr::makeBinop(NdOp::INT_AND, local(0),
                                      HighExpr::makeConst(1u << (I - 1), 8));
      Test.Body.push_back(assign(Test.Addr + 4, 1, I));
      if (I < 6)
        Test.Body.push_back(std::move(Step));
      if (I == 3) {
        auto Error = assign(Test.Addr + 8, 1, 42);
        Error.IsPhiCopy = true;
        Test.ElseBody.emplace_back().Kind = StmtKind::Block;
        Test.ElseBody.push_back(std::move(Error));
        if (Flip) {
          Test.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Test.Cond);
          Test.Body.swap(Test.ElseBody);
        }
      }
      Step = std::move(Test);
    }
    HighFunc F;
    F.Body = {assign(0x100, 1, 0), std::move(Step), result(0x180, local(1))};
    return F;
  };
  for (bool Flip : {false, true}) {
    SCOPED_TRACE(Flip);
    auto F = Make(Flip);
    const auto Before = F;
    ASSERT_TRUE(recoverHighSourceRegions(F));
    EXPECT_EQ(
        llvm::count_if(
            F.Body, [](const HighStmt &S) { return S.Kind == StmtKind::If; }),
        6);
    EXPECT_TRUE(gotoTargets(F.Body).empty());
    for (unsigned I = 0; I != 64; ++I)
      EXPECT_EQ(execute(F, I, true), execute(Before, I, true)) << I;
    EXPECT_EQ(execute(F, 3, true), 42u);
    EXPECT_FALSE(recoverHighSourceRegions(F));
  }
}

TEST(HighControlFlowSemantics, RejectingCallsGuardTheSuccessfulContinuation) {
  auto Reject = [](va_t At) {
    HighStmt S;
    S.Kind = StmtKind::Call;
    S.Addr = At;
    S.CallExpr = HighExpr::makeCall("reject", 0x3000, {local(1)});
    S.CallExpr->DoesNotReturn = true;
    return S;
  };
  HighStmt Small;
  Small.Kind = StmtKind::If;
  Small.Addr = 0x1020;
  Small.Cond =
      HighExpr::makeBinop(NdOp::INT_LESS, local(0), HighExpr::makeConst(8, 8));
  Small.Body = {result(0x1024, local(1))};
  HighStmt Nonzero;
  Nonzero.Kind = StmtKind::If;
  Nonzero.Addr = 0x1000;
  Nonzero.Cond = local(0);
  Nonzero.Body = {assign(0x1010, 1, 3), Small, assign(0x1030, 1, 2),
                  Reject(0x1034)};
  HighFunc F;
  F.Body = {Nonzero, assign(0x1040, 1, 1), Reject(0x1044)};
  const auto Original = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  ASSERT_EQ(F.Body.size(), 4u);
  EXPECT_EQ(F.Body[1].Addr, 0x1010u);
  EXPECT_EQ(F.Body[3].Addr, 0x1024u);
  for (unsigned I : {0u, 2u}) {
    const auto &Guard = F.Body[I];
    ASSERT_EQ(Guard.Kind, StmtKind::If);
    ASSERT_EQ(Guard.Body.size(), 2u);
    EXPECT_EQ(Guard.Body.front().Addr, I ? 0x1030u : 0x1040u);
    EXPECT_EQ(Guard.Body.back().Addr, I ? 0x1034u : 0x1044u);
    EXPECT_EQ(Guard.Body.back().Kind, StmtKind::Call);
  }
  for (unsigned I = 1; I != 8; ++I)
    EXPECT_EQ(execute(F, I), execute(Original, I));
  EXPECT_FALSE(recoverHighSourceRegions(F));

  // A returning error reporter must not fall through to the success path.
  F = Original;
  F.Body.back().CallExpr->DoesNotReturn = false;
  EXPECT_FALSE(recoverHighSourceRegions(F));
  EXPECT_EQ(F.Body.front().Body.front().Addr, 0x1010u);
}

TEST(HighControlFlowSemantics, OnlyOneLatchArmRetriesTheHeader) {
  auto Next = assign(0x24, 1, 0);
  Next.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
  HighStmt Leave, Retry, Last, Header, Loop;
  Leave.Kind = StmtKind::Break;
  Retry.Kind = StmtKind::Continue;
  Last.Kind = StmtKind::IfElse;
  Last.Addr = 0x28;
  Last.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(1), HighExpr::makeConst(4, 8));
  Last.Body = {assign(0x2C, 1, 40)};
  Last.ElseBody = {Next, Retry};
  Header.Kind = StmtKind::If;
  Header.Addr = 0x20;
  Header.Cond = HighExpr::makeBinop(NdOp::INT_LESS, local(1), local(0));
  Loop.Kind = StmtKind::While;
  for (bool Flip : {false, true}) {
    Header.Body = {assign(0x22, 2, 5), Last};
    Loop.Body = {Header, Leave};
    HighFunc F;
    F.Body = {assign(0x10, 1, 0), Loop, result(0x30, local(1))};
    const auto Before = F;
    ASSERT_TRUE(recoverHighSourceRegions(F));
    ASSERT_EQ(F.Body[1].Kind, StmtKind::While);
    EXPECT_EQ(F.Body[1].Cond, Header.Cond);
    EXPECT_EQ(F.Body[1].sourceAddress(), Header.Addr);
    const auto &Body = F.Body[1].Body;
    ASSERT_EQ(Body.size(), 3u);
    ASSERT_EQ(Body[1].Kind, StmtKind::If);
    ASSERT_EQ(Body[1].Body.size(), 2u);
    EXPECT_EQ(Body[1].Body.back().Kind, StmtKind::Break);
    EXPECT_EQ(Body.back().Addr, Next.Addr);
    for (unsigned I : {0, 1, 4, 5, 41}) {
      EXPECT_EQ(execute(F, I), execute(Before, I)) << I;
      EXPECT_EQ(execute(F, I), I <= 4 ? I : 40u) << I;
    }
    EXPECT_FALSE(recoverHighSourceRegions(F));
    if (!Flip) {
      std::swap(Last.Body, Last.ElseBody);
      Last.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Last.Cond);
    }
  }
  // A prefix executes even on the last trip. It cannot move below the test.
  Loop.Body.insert(Loop.Body.begin(), assign(0x18, 1, 9));
  HighFunc F;
  F.Body = {Loop};
  EXPECT_FALSE(recoverHighSourceRegions(F));
  EXPECT_FALSE(F.Body.front().Cond);
}

TEST(HighControlFlowSemantics, LeadingExitStillTestsZeroTripsAndContinues) {
  auto Increment = assign(0x24, 1, 0);
  Increment.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
  HighStmt Stop;
  Stop.Kind = StmtKind::If;
  Stop.Addr = 0x20;
  Stop.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(1), local(0));
  Stop.Body.emplace_back().Kind = StmtKind::Break;
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Body = {Stop, Increment};
  Loop.Body.emplace_back().Kind = StmtKind::Continue;
  HighFunc F;
  F.Body = {assign(0x10, 1, 0), Loop, result(0x30, local(1))};
  const auto Before = F;
  unsigned Observed = 0;
  ASSERT_TRUE(
      recoverHighSourceRegions(F, [&](const HighStmt &A, const HighStmt &B) {
        EXPECT_EQ(A.sourceAddress(), Stop.Addr);
        EXPECT_EQ(B.sourceAddress(), Stop.Addr);
        ++Observed;
      }));
  EXPECT_EQ(Observed, 1u);
  ASSERT_EQ(F.Body[1].Kind, StmtKind::While);
  EXPECT_TRUE(F.Body[1].Cond);
  EXPECT_EQ(F.Body[1].Body.size(), 2u);
  for (unsigned I = 0; I != 32; ++I)
    EXPECT_EQ(execute(F, I), execute(Before, I)) << I;
  EXPECT_FALSE(recoverHighSourceRegions(F));

  // A computation before the exit test still runs on the last trip.
  Loop.Body = {Increment, Stop};
  Loop.Body.emplace_back().Kind = StmtKind::Continue;
  F.Body[1] = Loop;
  EXPECT_FALSE(recoverHighSourceRegions(F));
  EXPECT_FALSE(F.Body[1].Cond);
}

TEST(HighControlFlowSemantics, FinalLoopCanReleaseItsOnlyReturningArm) {
  HighStmt Anchor;
  Anchor.Kind = StmtKind::Block;
  Anchor.Addr = 0x1c;
  HighStmt Done;
  Done.Kind = StmtKind::If;
  Done.Addr = 0x20;
  Done.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(1), local(0));
  Done.Body = {assign(0x40, 2, 7), result(0x44, local(2))};
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.LoopHeaderAddr = Anchor.Addr;
  auto Increment = assign(0x24, 1, 0);
  Increment.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
  Loop.Body = {Anchor, Done, Increment};
  Loop.Body.emplace_back().Kind = StmtKind::Continue;
  HighFunc F;
  F.Body = {assign(0x10, 1, 0), Loop};
  const auto Before = F;
  unsigned Moves = 0;
  ASSERT_TRUE(recoverHighSourceRegions(
      F, [&](const HighStmt &From, const HighStmt &To) {
        EXPECT_EQ(From.sourceAddress(), Done.Addr);
        EXPECT_EQ(To.sourceAddress(), Done.Addr);
        ++Moves;
      }));
  EXPECT_EQ(Moves, 1u);
  ASSERT_EQ(F.Body.size(), 4u);
  ASSERT_EQ(F.Body[1].Kind, StmtKind::While);
  ASSERT_TRUE(F.Body[1].Cond);
  EXPECT_EQ(F.Body[1].LoopHeaderAddr, Anchor.Addr);
  EXPECT_EQ(F.Body[2].Addr, 0x40u);
  EXPECT_EQ(F.Body[3].Addr, 0x44u);
  for (unsigned I = 0; I != 32; ++I)
    EXPECT_EQ(execute(F, I), execute(Before, I));
  EXPECT_FALSE(recoverHighSourceRegions(F));

  // Another break must not acquire the returning arm's actions.
  F = Before;
  F.Body[1].Body.back().Kind = StmtKind::Break;
  EXPECT_FALSE(recoverHighSourceRegions(F));
  EXPECT_FALSE(execute(F, 1));

  // Moving the latch would turn a continue into another evaluation.
  F = Before;
  F.Body[1].Body = {Increment, Done};
  const auto Post = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  ASSERT_EQ(F.Body[1].Kind, StmtKind::DoWhile);
  for (unsigned I = 1; I != 32; ++I)
    EXPECT_EQ(execute(F, I), execute(Post, I));
  F = Post;
  HighStmt Bypass;
  Bypass.Kind = StmtKind::If;
  Bypass.Cond = local(2);
  Bypass.Body.emplace_back().Kind = StmtKind::Continue;
  F.Body[1].Body.insert(F.Body[1].Body.begin(), Bypass);
  EXPECT_FALSE(recoverHighSourceRegions(F));
}

TEST(HighControlFlowSemantics, RetryTestsAtTheLatchUnlessContinueBypassesIt) {
  auto Increment = assign(0x20, 1, 0);
  Increment.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
  HighStmt Exit;
  Exit.Kind = StmtKind::If;
  Exit.Addr = 0x30;
  Exit.Cond = HighExpr::makeBinop(
      NdOp::INT_EQUAL, local(1),
      HighExpr::makeBinop(NdOp::INT_ADD, local(0), HighExpr::makeConst(1, 8)));
  Exit.Body.emplace_back().Kind = StmtKind::Break;
  HighStmt Retry;
  Retry.Kind = StmtKind::While;
  Retry.Body = {Increment, Exit};
  HighFunc F;
  F.Body = {assign(0x10, 1, 0), Retry, result(0x40, local(1))};
  auto Before = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  ASSERT_EQ(F.Body[1].Kind, StmtKind::DoWhile);
  EXPECT_EQ(F.Body[1].Body.size(), 1u);
  EXPECT_EQ(F.Body[1].sourceAddress(), Exit.Addr);
  for (unsigned I = 0; I != 32; ++I) {
    EXPECT_EQ(execute(Before, I), I + 1);
    EXPECT_EQ(execute(F, I), I + 1);
  }

  // A continue inside a switch belongs to the outer loop. It skips the
  // test when the count is one; the next odd count is three.
  HighStmt Dispatch;
  Dispatch.Kind = StmtKind::Switch;
  Dispatch.SwitchExpr = local(1);
  Dispatch.Cases.emplace_back().Value = 1;
  Dispatch.Cases.front().Body.emplace_back().Kind = StmtKind::Continue;
  Exit.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(1), HighExpr::makeConst(1, 8));
  Before.Body[1].Body = {Increment, Dispatch, Exit};
  EXPECT_FALSE(recoverHighSourceRegions(Before));
  EXPECT_EQ(execute(Before, 0), 3u);

  // An ordinary header condition can prevent the very first attempt.
  Before.Body[1].Body = {Increment, Exit};
  Before.Body[1].Cond = local(0);
  EXPECT_FALSE(recoverHighSourceRegions(Before));
  EXPECT_EQ(execute(Before, 0), 0u);
  EXPECT_EQ(execute(Before, 1), 1u);
}

TEST(HighControlFlowSemantics, ExplicitRetryFallsThroughOnlyAfterItsCopies) {
  auto Increment = assign(0x20, 1, 0);
  Increment.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
  HighStmt Again;
  Again.Kind = StmtKind::If;
  Again.Addr = 0x28;
  Again.Cond = HighExpr::makeBinop(NdOp::INT_LESS, local(1), local(0));
  Again.Body.emplace_back().Kind = StmtKind::Continue;
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Body = {Increment, Again};
  Loop.Body.emplace_back().Kind = StmtKind::Break;
  HighFunc F;
  F.Body = {assign(0x10, 1, 0), Loop, result(0x40, local(1))};
  auto Before = F;
  unsigned Moves = 0;
  ASSERT_TRUE(recoverHighSourceRegions(
      F, [&](const HighStmt &From, const HighStmt &To) {
        EXPECT_EQ(From.sourceAddress(), Again.Addr);
        EXPECT_EQ(To.sourceAddress(), Again.Addr);
        ++Moves;
      }));
  EXPECT_EQ(Moves, 1u);
  EXPECT_EQ(F.Body[1].Kind, StmtKind::DoWhile);
  EXPECT_EQ(F.Body[1].Body.size(), 1u);
  for (unsigned I = 0; I != 32; ++I) {
    EXPECT_EQ(execute(F, I), std::max(I, 1u));
    EXPECT_EQ(execute(F, I), execute(Before, I));
  }

  // The last trip must not run the back-edge transfer.
  auto Copy = assign(0x30, 2, 0);
  Copy.Val = local(1);
  Copy.IsPhiCopy = true;
  Loop.Body[1].Body.insert(Loop.Body[1].Body.begin(), Copy);
  F.Body = {assign(0x10, 1, 0), assign(0x14, 2, 0), Loop,
            result(0x40, local(2))};
  Before = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  const auto &Code = F.Body[2].Body;
  ASSERT_EQ(F.Body[2].Kind, StmtKind::While);
  ASSERT_EQ(Code.size(), 3u);
  ASSERT_EQ(Code[1].Kind, StmtKind::If);
  ASSERT_EQ(Code[1].Body.size(), 1u);
  EXPECT_EQ(Code[1].Body.front().Kind, StmtKind::Break);
  EXPECT_TRUE(Code.back().IsPhiCopy);
  EXPECT_EQ(Code.back().sourceAddress(), Copy.Addr);
  EXPECT_FALSE(recoverHighSourceRegions(F));
  for (unsigned I = 0; I != 32; ++I) {
    EXPECT_EQ(execute(F, I), I ? I - 1 : 0u);
    EXPECT_EQ(execute(F, I), execute(Before, I));
  }

  // An earlier switch continue must bypass the positive retry as well.
  HighStmt Skip;
  Skip.Kind = StmtKind::Switch;
  Skip.SwitchExpr = local(1);
  Skip.Cases.emplace_back().Value = 1;
  Skip.Cases.front().Body.emplace_back().Kind = StmtKind::Continue;
  Loop.Body = {Increment, Skip, Again};
  Loop.Body.emplace_back().Kind = StmtKind::Break;
  F.Body = {assign(0x10, 1, 0), Loop, result(0x40, local(1))};
  Before = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_EQ(F.Body[1].Kind, StmtKind::While);
  EXPECT_EQ(execute(F, 1), 2u);
  EXPECT_EQ(execute(F, 1), execute(Before, 1));

  // A pretest still controls entry, even if the last test is a bare retry.
  Loop.Body.erase(Loop.Body.begin() + 1);
  Loop.Cond = local(0);
  F.Body[1] = Loop;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_EQ(F.Body[1].Kind, StmtKind::While);
  EXPECT_EQ(execute(F, 0), 0u);
  EXPECT_EQ(execute(F, 7), 7u);

  // With no prefix or other test the positive retry is the entire header.
  // Transfer the value only on successful trips, including the last one.
  Again.Body.insert(Again.Body.begin(), {Increment, Copy});
  Loop.Cond.reset();
  Loop.Body = {Again};
  Loop.Body.emplace_back().Kind = StmtKind::Break;
  F.Body = {assign(0x10, 1, 0), assign(0x14, 2, 0), Loop,
            result(0x40, local(2))};
  Before = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_EQ(F.Body[2].Kind, StmtKind::While);
  EXPECT_EQ(F.Body[2].Cond, Again.Cond);
  ASSERT_EQ(F.Body[2].Body.size(), 2u);
  EXPECT_TRUE(F.Body[2].Body.back().IsPhiCopy);
  EXPECT_FALSE(recoverHighSourceRegions(F));
  for (unsigned I = 0; I != 32; ++I)
    EXPECT_EQ(execute(F, I), execute(Before, I));
}

TEST(HighControlFlowSemantics,
     BooleanExitTransfersUseTheBitOnlyOnTheirOwnEdge) {
  auto Check = [](bool Distinct, bool Ordinary) {
    auto Arm = [Distinct](va_t At, unsigned Value, bool Mask) {
      auto Copy = assign(At, 1, Value);
      Copy.IsPhiCopy = true;
      auto Read = local(1);
      if (Mask)
        Read =
            HighExpr::makeBinop(NdOp::INT_AND, Read, HighExpr::makeConst(1, 8));
      // A shared source location is not a second branch target.
      auto Exit = result(Distinct ? At + 4 : 0, Read);
      if (!Distinct)
        Exit.NonEntryInstruction = At;
      return std::vector<HighStmt>{Copy, Exit};
    };
    HighFunc F;
    F.Body = {conditional(0x1000, 0x1100)};
    auto Zero = Arm(0x1004, 0, false);
    auto One = Arm(0x1100, Ordinary ? 2 : 1, true);
    // A named assignment is not a transfer. A mask can change a value
    // other than zero or one. Neither is a reason to return the input.
    if (Ordinary)
      Zero.front().IsPhiCopy = false;
    F.Body.insert(F.Body.end(), Zero.begin(), Zero.end());
    F.Body.insert(F.Body.end(), One.begin(), One.end());
    const auto Before = F;
    ASSERT_TRUE(recoverHighSourceRegions(F));
    EXPECT_TRUE(gotoTargets(F.Body).empty());
    unsigned Copies = 0, Literals = 0;
    std::set<va_t> Returns;
    walkStmts(F.Body, [&](const HighStmt &S) {
      Copies += S.Kind == StmtKind::Assign;
      if (S.Kind == StmtKind::Return) {
        Returns.insert(S.sourceAddress());
        Literals += S.RetVal && S.RetVal->Kind == ExprKind::Const;
      }
    });
    // Do not lose a separate instruction just to remove a temporary.
    const bool Keep = Distinct || Ordinary;
    EXPECT_EQ(Copies, Keep ? 2u : 0u);
    EXPECT_EQ(Literals, Keep ? 0u : 2u);
    EXPECT_EQ(Returns, Distinct ? (std::set<va_t>{0x1008, 0x1104})
                                : (std::set<va_t>{0x1004, 0x1100}));
    for (auto I : {0u, 1u, 256u})
      EXPECT_EQ(execute(F, I, true), execute(Before, I, true));
  };
  for (bool Distinct : {false, true})
    for (bool Ordinary : {false, true})
      Check(Distinct, Ordinary);
}

HighFunc nestedLoopGuards(bool WithPrefix) {
  auto Arg = local(0);
  Arg->Var.Kind = MedVar::Param;
  HighStmt Step = assign(0x2040, 1, 51);
  for (unsigned I = 0; I < 9; ++I) {
    HighStmt Test;
    Test.Kind = StmtKind::IfElse;
    Test.Addr = 0x2000 + 4 * I;
    Test.Cond = HighExpr::makeBinop(NdOp::INT_AND, Arg,
                                    HighExpr::makeConst(1u << I, 8));
    if (WithPrefix)
      Test.Body.push_back(assign(0x2080 + 4 * I, 3, 100 + I));
    Test.Body.push_back(std::move(Step));
    Test.ElseBody.push_back(assign(0x2100 + 4 * I, 1, I));
    Step = std::move(Test);
  }
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Cond = local(2);
  Loop.Body = {Step, assign(0x2200, 2, 0)};
  HighFunc F;
  F.Name = "guarded_loop";
  F.Entry = 0x1000;
  F.ReturnType = NdType::makeInt(8, false);
  F.Params.push_back({"bits", Arg->Type});
  F.Body = {
      assign(0x1000, 2, 1), assign(0x1004, 3, 0), Loop,
      result(0x2300, HighExpr::makeBinop(NdOp::INT_ADD, local(1), local(3)))};
  return F;
}

TEST(HighControlFlowSemantics, LoopElseIfChainNeedsNoSavedDecisions) {
  // The true arm alone contains the next test. The writer can invert it
  // and keep the whole ladder at one indentation without rewriting IR.
  auto F = nestedLoopGuards(false);
  EXPECT_FALSE(recoverHighSourceRegions(F));
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(HighCEmitter().emit({F}, Stream, {}));
  EXPECT_EQ(llvm::StringRef(Source).count("} else if ("), 8u) << Source;
  EXPECT_EQ(Source.find("goto "), std::string::npos) << Source;
}

TEST(HighControlFlowSemantics, DeepLoopGuardsDoNotNeedResidualJumps) {
  // The assignment before each inner test prevents an else-if chain.
  // Each prefix contributes to the result when the next test fails.
  auto F = nestedLoopGuards(true);
  const auto Original = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_TRUE(gotoTargets(F.Body).empty());
  auto Depth = [](auto &&Self, const std::vector<HighStmt> &Code) -> unsigned {
    unsigned Max = 0;
    for (const auto &S : Code)
      Max = std::max(Max,
                     1 + std::max(Self(Self, S.Body), Self(Self, S.ElseBody)));
    return Max;
  };
  EXPECT_LE(Depth(Depth, F.Body), 5u);
  for (unsigned Bits = 0; Bits < 512; ++Bits)
    EXPECT_EQ(execute(F, Bits, true), execute(Original, Bits, true));
  EXPECT_FALSE(recoverHighSourceRegions(F));
}

TEST(HighControlFlowSemantics, DetachedReturnKeepsItsEmptyEntryMarkers) {
  auto F = nestedLoopGuards(true);
  auto &Note = F.Body.emplace_back();
  Note.Kind = StmtKind::Nop;
  Note.Addr = 0x2400;
  auto &Block = F.Body.emplace_back();
  Block.Kind = StmtKind::Block;
  Block.Addr = 0x2404;
  F.Body.push_back(result(0x2408, HighExpr::makeConst(77, 8)));
  const auto Before = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_TRUE(gotoTargets(F.Body).empty());
  ASSERT_GE(F.Body.size(), 3u);
  for (unsigned I = 1; I <= 3; ++I) {
    const auto &Old = Before.Body[Before.Body.size() - I];
    const auto &New = F.Body[F.Body.size() - I];
    EXPECT_EQ(New.Kind, Old.Kind);
    EXPECT_EQ(New.Addr, Old.Addr);
  }
  EXPECT_EQ(F.Body.back().RetVal, Before.Body.back().RetVal);
  for (unsigned Bits = 0; Bits < 512; ++Bits)
    EXPECT_EQ(execute(F, Bits, true), execute(Before, Bits, true));
  EXPECT_FALSE(recoverHighSourceRegions(F));

  // No statement that changes a value is a detached marker.
  F = Before;
  F.Body[F.Body.size() - 2] = assign(0x2404, 1, 77);
  EXPECT_FALSE(recoverHighSourceRegions(F));
}

TEST(HighControlFlowSemantics, CrossedBranchesKeepWideDecisionsAndAssignments) {
  auto Bit = [](unsigned Mask) {
    return HighExpr::makeBinop(NdOp::INT_AND, local(0),
                               HighExpr::makeConst(Mask, 8));
  };
  auto Choice = [&](unsigned Mask, va_t Yes, va_t No) {
    HighStmt S;
    S.Kind = StmtKind::IfElse;
    S.Cond = Bit(Mask);
    S.Body = {jump(0, Yes)};
    S.ElseBody = {jump(0, No)};
    return S;
  };
  auto Gate = Choice(1, 0x2000, 0x3000);
  Gate.Body = {assign(0x1010, 1, 13), Choice(256, 0x2000, 0x3000)};
  Gate.ElseBody = {assign(0x1020, 1, 27), Choice(512, 0x3000, 0x2000)};
  Gate.Body.back().Addr = 0x1014;
  Gate.ElseBody.back().Addr = 0x1024;
  auto Update = [](va_t Addr, NdOp Op) {
    auto S = assign(Addr, 1, 0);
    S.Val = HighExpr::makeBinop(Op, local(1), HighExpr::makeConst(7, 8));
    return S;
  };
  HighFunc F;
  F.Body = {Gate, Update(0x2000, NdOp::INT_ADD), jump(0, 0x4000),
            Update(0x3000, NdOp::INT_SUB), result(0x4000, local(1))};
  const auto Before = F;
  std::set<va_t> Saved;
  ASSERT_TRUE(recoverHighSourceRegions(
      F, [&](const HighStmt &From, const HighStmt &To) {
        if (To.Kind == StmtKind::Assign) {
          EXPECT_EQ(To.sourceAddress(), From.sourceAddress());
          EXPECT_TRUE(To.Val);
          Saved.insert(To.sourceAddress());
        }
      }));
  EXPECT_EQ(Saved, (std::set<va_t>{0x1014, 0x1024}));
  EXPECT_TRUE(gotoTargets(F.Body).empty());
  EXPECT_FALSE(recoverHighSourceRegions(F));
  for (unsigned I = 0; I != 1024; ++I)
    EXPECT_EQ(execute(F, I, true), execute(Before, I, true)) << I;
}

TEST(HighControlFlowSemantics, BranchEntryAnchorNamesTheTestNotItsFirstArm) {
  HighStmt Anchor;
  Anchor.Kind = StmtKind::Block;
  Anchor.Addr = 0x2000;
  HighStmt Branch;
  Branch.Kind = StmtKind::IfElse;
  Branch.Addr = Anchor.Addr;
  Branch.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(2, 8));
  Branch.Body = {Anchor, result(0x2004, HighExpr::makeConst(3, 8))};
  Branch.ElseBody = {result(0x2008, local(1))};
  HighFunc F;
  F.Body = {assign(0x1000, 1, 19), conditional(0x1004, Anchor.Addr),
            assign(0x1008, 1, 27), Branch};
  const auto Before = F;
  EXPECT_FALSE(buildHighSourceFlowGraph(F).Diagnostics.Complete);
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_TRUE(gotoTargets(F.Body).empty());
  for (unsigned I = 0; I < 4; ++I)
    EXPECT_EQ(execute(F, I, true), execute(Before, I, true));
}

TEST(HighControlFlowSemantics, RegionBudgetCountsBlocksNotAssignments) {
  HighFunc F;
  F.Body = {assign(0x1000, 1, 13), conditional(0x1004, 0x9000)};
  const auto Count = limits::ir::kSourceRegionBlocks + 1;
  for (size_t I = 0; I < Count; ++I)
    F.Body.push_back(assign(0x1008 + I * 4, 1, I));
  F.Body.push_back(result(0x9000, local(1)));
  const auto Before = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_TRUE(gotoTargets(F.Body).empty());
  size_t Writes = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Assign)
      ++Writes;
  });
  EXPECT_EQ(Writes, Count + 1);
  for (unsigned I : {0u, 1u, 256u})
    EXPECT_EQ(execute(F, I), execute(Before, I));
}

TEST(HighControlFlowSemantics, SourceRegionsKeepTheImplicitExitLast) {
  // A jump over a store does not require a return statement. Falling off
  // the function must still be possible, but not into the opposite arm.
  HighFunc F;
  F.Body = {conditional(0x1000, 0x1020), assign(0x1004, 1, 7),
            assign(0x1020, 2, 8)};
  ASSERT_TRUE(recoverHighSourceRegions(F));
  ASSERT_EQ(F.Body.size(), 2u);
  ASSERT_EQ(F.Body.front().Kind, StmtKind::If);
  ASSERT_EQ(F.Body.front().Body.size(), 1u);
  EXPECT_EQ(F.Body.front().Body.front().Addr, 0x1004u);
  EXPECT_EQ(F.Body.back().Kind, StmtKind::Assign);
  EXPECT_EQ(F.Body.back().Addr, 0x1020u);
  EXPECT_TRUE(gotoTargets(F.Body).empty());
}

TEST(HighControlFlowSemantics, NestedEmptyAnchorBelongsToItsTest) {
  HighStmt Empty;
  Empty.Kind = StmtKind::Block;
  HighStmt Anchor = Empty;
  Anchor.Body = {Empty};
  Anchor.Addr = 0x2000;
  HighStmt Branch;
  Branch.Kind = StmtKind::IfElse;
  Branch.Addr = Anchor.Addr;
  Branch.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(2, 8));
  Branch.Body = {Anchor, result(0x2004, local(1))};
  Branch.ElseBody = {result(0x2008, HighExpr::makeConst(7, 8))};
  HighFunc F;
  F.Body = {assign(0x1000, 1, 3), conditional(0x1004, Anchor.Addr),
            assign(0x1008, 1, 19), Branch};
  const auto Before = F;
  ASSERT_FALSE(buildHighSourceFlowGraph(F).Diagnostics.Complete);
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_TRUE(gotoTargets(F.Body).empty());
  for (unsigned I = 0; I != 4; ++I)
    EXPECT_EQ(execute(F, I, true), execute(Before, I, true));
  Anchor.Body = {assign(0x200c, 1, 41)};
  F = Before;
  F.Body.back().Body.front() = Anchor;
  EXPECT_FALSE(recoverHighSourceRegions(F));
}

TEST(HighControlFlowSemantics, EmptyAnchorAfterFalseEdgeCopiesKeepsTheTest) {
  HighStmt Anchor;
  Anchor.Kind = StmtKind::Block;
  Anchor.Addr = 0x2000;
  HighStmt Gate;
  Gate.Kind = StmtKind::If;
  Gate.Addr = Anchor.Addr;
  Gate.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(2, 8));
  Gate.Body = {result(0x2010, local(1))};
  auto Copy = assign(0, 1, 37);
  Copy.IsPhiCopy = true;
  HighFunc F;
  F.Body = {assign(0x1000, 1, 13),
            conditional(0x1004, Anchor.Addr),
            assign(0x1008, 1, 19),
            Gate,
            Copy,
            Anchor,
            result(0x2020, local(1))};
  auto Before = F;
  ASSERT_FALSE(buildHighSourceFlowGraph(F).Diagnostics.Complete);
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_TRUE(gotoTargets(F.Body).empty());
  for (unsigned I : {0u, 1u, 2u, 3u, 256u})
    EXPECT_EQ(execute(F, I, true), execute(Before, I, true));
  // A real instruction or an independently addressable copy in the gap
  // isn't evidence that these two entries describe the same branch.
  for (bool Named : {false, true}) {
    F = Before;
    F.Body[4].IsPhiCopy = Named;
    F.Body[4].Addr = Named ? 0x2014 : 0;
    EXPECT_FALSE(recoverHighSourceRegions(F));
  }
}

TEST(HighControlFlowSemantics, EmptyAnchorAtTheHeadOfAnUnconditionalLoop) {
  HighStmt Anchor;
  Anchor.Kind = StmtKind::Block;
  Anchor.Addr = 0x2000;
  HighStmt If;
  If.Kind = StmtKind::IfElse;
  If.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(2, 8));
  If.Body = {Anchor, result(0x2010, local(1))};
  If.ElseBody = {result(0x2020, HighExpr::makeConst(7, 8))};
  HighStmt Head;
  Head.Kind = StmtKind::While;
  Head.LoopHeaderAddr = Head.Addr = Anchor.Addr;
  Head.Body = {If};
  HighFunc F;
  F.Body = {assign(0x1000, 1, 13), conditional(0x1004, Anchor.Addr),
            assign(0x1008, 1, 19), Head};
  const auto Before = F;
  for (bool Explicit : {false, true}) {
    F = Before;
    if (Explicit)
      F.Body.back().Cond = HighExpr::makeConst(1, 1);
    ASSERT_FALSE(buildHighSourceFlowGraph(F).Diagnostics.Complete);
    ASSERT_TRUE(recoverHighSourceRegions(F));
    EXPECT_TRUE(gotoTargets(F.Body).empty());
    for (unsigned I = 0; I != 4; ++I)
      EXPECT_EQ(execute(F, I, true), execute(Before, I, true));
  }
  F = Before;
  F.Body.back().Body.front().Addr = 0x2004;
  EXPECT_FALSE(recoverHighSourceRegions(F));
  F = Before;
  F.Body.back().Cond = local(1);
  EXPECT_FALSE(recoverHighSourceRegions(F));
}

TEST(HighControlFlowSemantics, AProvenStopDoesNotSelectANormalExit) {
  // The first or the second check can call err. Only a proof, not its
  // name, can make this an exit rather than another way to reach the sum.
  for (bool Proven : {false, true}) {
    HighStmt Call;
    Call.Kind = StmtKind::Call;
    Call.Addr = 0x1020;
    Call.CallExpr = HighExpr::makeCall("err", 0x3000, {});
    Call.CallExpr->DoesNotReturn = Proven;
    auto Check = conditional(0x1004, Call.Addr);
    Check.Cond =
        HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(1, 8));
    auto Skip = conditional(0x100c, 0x2100);
    Skip.Cond = HighExpr::makeBinop(NdOp::INT_AND, local(0),
                                    HighExpr::makeConst(256, 8));
    HighFunc F;
    auto Add = assign(0x2100, 2, 0);
    Add.Val =
        HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(7, 8));
    F.Body = {
        assign(0x1000, 1, 0),    Check, assign(0x1008, 1, 10), Skip, Call, Add,
        result(0x2104, local(2))};
    ASSERT_TRUE(recoverHighSourceRegions(F));
    EXPECT_TRUE(gotoTargets(F.Body).empty());
    unsigned Calls = 0;
    walkStmts(F.Body, [&](HighStmt &S) {
      if (Proven)
        EXPECT_FALSE(S.Kind == StmtKind::Assign && S.KeepsName);
      if (S.Kind != StmtKind::Call)
        return;
      ++Calls;
      EXPECT_EQ(S.Addr, Call.Addr);
      S = Proven ? result(S.Addr, HighExpr::makeConst(31, 8))
                 : assign(S.Addr, 1, 13);
    });
    ASSERT_EQ(Calls, 1u);
    EXPECT_EQ(execute(F, 256, true), 17u);
    for (unsigned I : {0u, 1u, 257u})
      EXPECT_EQ(execute(F, I, true), Proven ? 31u : 20u);
  }
}

TEST(HighControlFlowSemantics, ExhaustiveSwitchCanLeaveAnUnusedValueReturn) {
  // The return after the switch lost its last predecessor. It is neither
  // the default return nor the statement to which the other cases jump.
  HighStmt Dispatch;
  Dispatch.Kind = StmtKind::Switch;
  Dispatch.SwitchExpr = local(0);
  Dispatch.Cases = {{1, {result(0x1004, HighExpr::makeConst(7, 8))}},
                    {2, {jump(0x1008, 0x2000)}}};
  Dispatch.DefaultBody = {jump(0x100c, 0x2000)};
  HighFunc F;
  auto Value =
      HighExpr::makeBinop(NdOp::INT_ADD, local(0), HighExpr::makeConst(5, 8));
  F.Body = {Dispatch, result(0, Value), assign(0x2000, 1, 13),
            result(0x2004, local(1))};
  auto Anchored = F;
  Anchored.Body[1].NonEntryInstruction = 0x1010;
  EXPECT_FALSE(recoverHighSourceRegions(Anchored));
  for (auto Read : {HighExpr::makeCall("observe", 0x3000, {}),
                    HighExpr::makeLoad(local(0), NdType::makeInt(8))}) {
    auto Observed = F;
    Observed.Body[1].RetVal = Read;
    EXPECT_FALSE(recoverHighSourceRegions(Observed));
  }
  for (bool Open : {false, true}) {
    SCOPED_TRACE(Open);
    if (Open)
      F.Body.front().DefaultBody.clear();
    auto After = F;
    ASSERT_TRUE(recoverHighSourceRegions(After));
    EXPECT_TRUE(gotoTargets(After.Body).empty());
    for (unsigned I : {0u, 1u, 2u, 256u})
      EXPECT_EQ(execute(After, I, true), execute(F, I, true));
  }
}

TEST(HighControlFlowSemantics, SharedCleanupKeepsBothLandingEntries) {
  // Supply the value that the unwinder passed at the first pad and test
  // entry through both the fallthrough and the second pad's label.
  MedVar Object;
  Object.Kind = MedVar::EHException;
  Object.Id = -1;
  Object.Size = 8;
  auto Input = assign(0x1000, 2, 0);
  Input.Dst = HighExpr::makeVar(Object);
  Input.Val = local(0);
  auto Copy = assign(0x1010, 1, 0);
  Copy.IsPhiCopy = true;
  Copy.Val = HighExpr::makeVar(Object);
  auto Other = Copy;
  Other.Addr = 0x1020;
  Other.Val = HighExpr::makeVar(Object);
  HighFunc F;
  F.Body = {Input, conditional(0x1004, 0x1020), Copy, jump(0x1010, 0x1030),
            Other, result(0x1030, local(1))};
  for (bool Anchor : {false, true}) {
    SCOPED_TRACE(Anchor);
    if (Anchor) {
      HighStmt Pad;
      Pad.Kind = StmtKind::Block;
      Pad.Addr = 0x1020;
      F.Body[4].Addr = 0x1024;
      F.Body.insert(F.Body.begin() + 4, Pad);
    }
    auto After = F;
    ASSERT_TRUE(shareLandingPadCopies(After));
    EXPECT_EQ(gotoTargets(After.Body), std::set<va_t>{0x1020});
    EXPECT_EQ(After.Body[2].Addr, 0x1010u);
    EXPECT_EQ(After.Body[4].Addr, 0x1020u);
    EXPECT_EQ(llvm::count_if(After.Body,
                             [](const HighStmt &S) { return S.IsPhiCopy; }),
              1);
    for (uint64_t Value : {0u, 1u, 127u})
      EXPECT_EQ(execute(After, Value, true), execute(F, Value, true));
  }
  auto Different = F;
  Different.Body[5].Val = local(0);
  EXPECT_FALSE(shareLandingPadCopies(Different));
  Different = F;
  Different.Body[4].Body.push_back(assign(0x1020, 2, 1));
  EXPECT_FALSE(shareLandingPadCopies(Different));
  Different = F;
  Different.Body[3].AbnormalExit = true;
  EXPECT_FALSE(shareLandingPadCopies(Different));
  Different = F;
  Different.Body.push_back(assign(0x1040, 1, 0));
  Different.Body.push_back(result(0x1030, local(1)));
  EXPECT_FALSE(shareLandingPadCopies(Different));
}

TEST(HighControlFlowSemantics, ShareTheWholeIncomingExceptionAndSelector) {
  MedVar Object, Kind;
  Object.Kind = MedVar::EHException;
  Object.Id = -1;
  Object.Size = 8;
  Kind.Kind = MedVar::EHSelector;
  Kind.Id = -2;
  Kind.Size = 8;
  auto Seed = assign(0x1000, 1, 37);
  Seed.Dst = HighExpr::makeVar(Object);
  auto Tag = assign(0x1004, 2, 0);
  Tag.Dst = HighExpr::makeVar(Kind);
  Tag.Val = local(0);
  auto Incoming = [](va_t At, int To, const MedVar &From) {
    auto Copy = assign(At, To, 0);
    Copy.IsPhiCopy = true;
    Copy.Val = HighExpr::makeVar(From);
    return Copy;
  };
  HighStmt Pad;
  Pad.Kind = StmtKind::Block;
  Pad.Addr = 0x1020;
  HighFunc F;
  F.Body = {
      Seed,
      Tag,
      conditional(0x1008, 0x1020),
      Incoming(0x1010, 1, Object),
      Incoming(0x1010, 2, Kind),
      jump(0x1010, 0x1030),
      Pad,
      Incoming(0x1024, 1, Object),
      Incoming(0x1024, 2, Kind),
      result(0x1030, HighExpr::makeBinop(NdOp::INT_SUB, local(1), local(2)))};
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    if (Reverse) {
      std::swap(F.Body[3], F.Body[4]);
      std::swap(F.Body[7], F.Body[8]);
    }
    auto After = F;
    ASSERT_TRUE(shareLandingPadCopies(After));
    EXPECT_FALSE(shareLandingPadCopies(After));
    EXPECT_EQ(gotoTargets(After.Body), std::set<va_t>{0x1020});
    EXPECT_EQ(llvm::count_if(After.Body,
                             [](const HighStmt &S) { return S.IsPhiCopy; }),
              2);
    for (unsigned I : {3u, 4u, 5u})
      EXPECT_EQ(After.Body[I].Addr, 0x1010u);
    EXPECT_EQ(After.Body[6].Addr, 0x1020u);
    for (uint64_t X : {0u, 1u, 7u}) {
      EXPECT_EQ(execute(F, X, true), 37 - X);
      EXPECT_EQ(execute(After, X, true), 37 - X);
    }
  }
  // Equal suffixes alone do not justify entering the second pad.
  auto Different = F;
  Different.Body[7].Val = HighExpr::makeVar(Object);
  EXPECT_FALSE(shareLandingPadCopies(Different));
  Different = F;
  Different.Body[3].Dst = local(3);
  EXPECT_FALSE(shareLandingPadCopies(Different));
  Different = F;
  Different.Body[3].Addr = 0x100c;
  EXPECT_FALSE(shareLandingPadCopies(Different));
  Different = F;
  Different.Body[7].IsPhiCopy = false;
  EXPECT_FALSE(shareLandingPadCopies(Different));
  Different = F;
  std::swap(Different.Body[7], Different.Body[8]);
  EXPECT_FALSE(shareLandingPadCopies(Different));
  Different = F;
  Different.Body.insert(Different.Body.begin() + 8, assign(0x1024, 3, 10));
  EXPECT_FALSE(shareLandingPadCopies(Different));
  Different = F;
  Different.Body[5].GotoTarget = 0x1024;
  EXPECT_FALSE(shareLandingPadCopies(Different));
}

TEST(HighControlFlowSemantics, DetachedReturnStaysAfterTheLastExit) {
  HighStmt Anchor;
  Anchor.Kind = StmtKind::Block;
  Anchor.Addr = 0x2030;
  HighFunc F;
  F.Body = {conditional(0x1000, 0x2000),
            result(0x1004, HighExpr::makeConst(13, 8)),
            result(0x2000, HighExpr::makeConst(27, 8)), Anchor,
            result(0x2034, HighExpr::makeConst(42, 8))};
  const auto Before = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_TRUE(gotoTargets(F.Body).empty());
  EXPECT_EQ(F.Body.back().Addr, 0x2034u);
  for (unsigned I : {0u, 1u, 256u})
    EXPECT_EQ(execute(F, I, true), execute(Before, I, true));
}

TEST(HighControlFlowSemantics, DetachedLoopTailKeepsItsOnlySuccessor) {
  // The region builder does not drop disconnected writes. Only the
  // entry-aware unreachable-code pass can remove a non-falling span,
  // and only up to the next referenced entry.
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Addr = 0x1010;
  auto Choice = conditional(0x1014, 0x2000);
  Choice.Cond = local(1);
  Loop.Body = {Choice, assign(0x1020, 1, 13)};
  HighStmt Anchor;
  Anchor.Kind = StmtKind::Block;
  Anchor.Addr = 0x1030;
  HighFunc F;
  auto Prepare = assign(0x1000, 1, 0);
  Prepare.Val = local(0);
  // Keep an actual operation after the join, not just a single-use return.
  auto Add = assign(0x2000, 2, 0);
  Add.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(19, 8));
  F.Body = {Prepare, Loop,
            Anchor,  assign(0x1034, 1, 42),
            Add,     result(0x2004, local(2))};
  EXPECT_FALSE(recoverHighSourceRegions(F));
  for (bool Enters : {false, true}) {
    auto G = F;
    if (Enters)
      G.Body[1].Body.front().Body.front().GotoTarget = Anchor.Addr;
    const auto Before = G;
    removeUnreachableCode(G.Body);
    ASSERT_TRUE(recoverHighSourceRegions(G));
    EXPECT_TRUE(gotoTargets(G.Body).empty());
    unsigned Retained = 0;
    walkStmts(G.Body, [&](const HighStmt &S) { Retained += S.Addr == 0x1034; });
    EXPECT_EQ(Retained, unsigned(Enters));
    for (unsigned I : {0u, 1u, 256u})
      EXPECT_EQ(execute(G, I, true), execute(Before, I, true));
  }
}

TEST(HighControlFlowSemantics, CopiedStoreAndReturnKeepTheSameJumpTarget) {
  HighStmt Store;
  Store.Kind = StmtKind::Store;
  Store.Addr = 0x1030;
  Store.StoreAddr = HighExpr::makeConst(0x3000, 8);
  Store.StoreVal = local(0);
  auto Read = assign(0x1034, 1, 0);
  Read.Val = HighExpr::makeLoad(Store.StoreAddr, NdType::makeInt(8));
  std::vector<HighStmt> Tail{Store, Read, result(0x1038, local(1))};
  HighStmt Switch;
  Switch.Kind = StmtKind::Switch;
  Switch.Addr = 0x1000;
  Switch.SwitchExpr = local(0);
  Switch.Cases = {{1, Tail}, {2, Tail}};
  Switch.DefaultBody = {jump(0x1010, Store.Addr)};
  HighFunc F;
  F.Body = {Switch};
  // Only the exact region graph may use the identical continuation.
  EXPECT_FALSE(buildHighSourceFlowGraph(F).Diagnostics.Complete);
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_TRUE(gotoTargets(F.Body).empty());
  for (uint64_t Input : {0u, 1u, 2u, 3u, 256u})
    EXPECT_EQ(execute(F, Input), Input);

  // An identical first statement is not enough, nor is an equal value
  // with a different memory observation.
  auto Reject = [&](auto Change) {
    F.Body = {Switch};
    Change(F.Body.front().Cases.back().Body);
    EXPECT_FALSE(recoverHighSourceRegions(F));
    EXPECT_EQ(gotoTargets(F.Body), std::set<va_t>{Store.Addr});
  };
  Reject([](auto &T) { T[0].ObservedStore = true; });
  Reject([](auto &T) { T[1].Val = HighExpr::makeConst(11, 8); });
  Reject([](auto &T) { T.back().RetVal = local(0); });
  Reject([](auto &T) { T.pop_back(); });
}

TEST(HighControlFlowSemantics, ASharedCaseRetriesAtTheSecondSwitch) {
  HighStmt First;
  First.Kind = StmtKind::Switch;
  First.Addr = 0x1004;
  First.SwitchExpr = local(0);
  First.Cases = {{0, {jump(0, 0x1020)}}, {1, {jump(0, 0x1030)}}};
  First.DefaultBody = {jump(0, 0x1010)};
  auto Retry = First;
  Retry.Addr = 0x1010;
  Retry.Cases = {{0, {jump(0, 0x1030)}}, {1, {jump(0, 0x1020)}}};
  Retry.DefaultBody = {assign(0, 0, 1), jump(0, 0x1010)};
  auto Add = [](va_t Address, uint64_t Value) {
    auto S = assign(Address, 1, Value);
    S.Val = HighExpr::makeBinop(NdOp::INT_ADD, local(1), S.Val);
    return S;
  };
  auto Again = conditional(0, 0x1010);
  Again.Body.insert(Again.Body.begin(), assign(0, 0, 0));
  HighFunc F;
  F.Body = {assign(0x1000, 1, 0),
            First,
            Retry,
            Add(0x1020, 1),
            Again,
            jump(0, 0x1040),
            Add(0x1030, 3),
            Again,
            jump(0, 0x1040),
            Add(0x1040, 5),
            result(0x1044, local(1))};
  auto Before = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_TRUE(gotoTargets(F.Body).empty());
  for (uint64_t Input : {0u, 1u, 2u, 256u}) {
    EXPECT_EQ(execute(F, Input), execute(Before, Input, true));
    EXPECT_EQ(execute(F, Input), !Input ? 6u : Input == 1 ? 11u : 9u);
  }
}

TEST(HighControlFlowSemantics, OnlyAClosedBodyMayMoveBeforeThePads) {
  HighFunc F;
  F.Entry = 0x1000;
  auto &EH = F.ExceptionMetadata.emplace();
  EH.CodeRange = {0x1000, 0x2024};
  EH.Personality = ExceptionPersonality::GxxPersonalityV0;
  auto &Table = EH.Itanium.emplace();
  Table.IsCallSiteAddressForm = true;
  ItaniumCallSite Site;
  Site.GuardedRange = {0x1004, 0x1008};
  Site.LandingPadVA = 0x2000;
  Table.CallSites = {Site};
  HighStmt Store;
  Store.Kind = StmtKind::Store;
  Store.Addr = 0x1000;
  Store.StoreAddr = HighExpr::makeConst(0x3000, 8);
  Store.StoreVal = local(0);
  HighStmt Read;
  Read.Kind = StmtKind::Call;
  Read.Addr = 0x1004;
  Read.CallExpr =
      HighExpr::makeCall("observe", 0x3100, {local(0), Store.StoreAddr});
  Read.CallExpr->CallSiteAddr = Read.Addr;
  F.Body = {Store,
            Read,
            conditional(0x1008, 0x1020),
            result(0x100C, HighExpr::makeConst(3, 8)),
            result(0x1020, HighExpr::makeConst(7, 8)),
            jump(0x2000, 0x2020),
            result(0x2010, HighExpr::makeConst(11, 8)),
            result(0x2020, HighExpr::makeConst(13, 8))};
  // The call-site table and the dispatch graph each supply an entry.
  auto Run = [](HighFunc &G) {
    return recoverHighSourceRegions(G, {}, {0x2010});
  };
  auto G = F;
  ASSERT_TRUE(Run(G));
  EXPECT_EQ(gotoTargets(G.Body), std::set<va_t>{0x2020});
  EXPECT_EQ(execute(G, 0), 3u);
  EXPECT_EQ(execute(G, 256), 7u);
  unsigned Sites = 0;
  walkStmts(G.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Call) {
      ++Sites;
      EXPECT_EQ(S.CallExpr, Read.CallExpr);
      EXPECT_EQ(S.Addr, Read.Addr);
    }
  });
  EXPECT_EQ(Sites, 1u);
  ASSERT_GE(G.Body.size(), 3u);
  EXPECT_EQ(G.Body[G.Body.size() - 3].Addr, 0x2000u);
  EXPECT_EQ(G.Body[G.Body.size() - 2].Addr, 0x2010u);
  for (va_t Entry : {0x2000u, 0x2010u}) {
    auto Unwind = G;
    Unwind.Body.insert(Unwind.Body.begin(), jump(0, Entry));
    EXPECT_EQ(execute(Unwind, 0, true), Entry == 0x2000 ? 13u : 11u);
  }
  auto Reject = [&](auto Change) {
    auto Copy = F;
    Change(Copy);
    const auto Before = gotoTargets(Copy.Body);
    EXPECT_FALSE(Run(Copy));
    EXPECT_EQ(gotoTargets(Copy.Body), Before);
  };
  Reject([](auto &H) { H.Body[2].Body.front().GotoTarget = 0x2000; });
  Reject([](auto &H) { H.Body[5].GotoTarget = 0x1020; });
  Reject([](auto &H) { H.Body[4] = assign(0x1020, 1, 5); });
  Reject([](auto &H) { H.Body[5].Addr = 0x2004; });
  Reject([](auto &H) {
    H.ExceptionMetadata->Itanium->ParseStatus = ExceptionParseStatus::Partial;
  });
  Reject([](auto &H) {
    H.ExceptionMetadata->Rust.emplace().LandingPads.emplace_back().PadVA =
        0x1020;
  });
  Reject([](auto &H) {
    H.ExceptionMetadata->Itanium->IsCallSiteAddressForm = false;
  });
  Reject([](auto &H) {
    H.ExceptionMetadata->Personality = ExceptionPersonality::None;
  });
}

TEST(HighControlFlowSemantics, ALoopRetriesBeforeItsLandingPads) {
  HighFunc F;
  F.Entry = 0x1000;
  auto &EH = F.ExceptionMetadata.emplace();
  EH.CodeRange = {0x1000, 0x2014};
  EH.Personality = ExceptionPersonality::RustEhPersonality;
  auto &Table = EH.Itanium.emplace();
  Table.IsCallSiteAddressForm = true;
  ItaniumCallSite Site;
  Site.GuardedRange = {0x1004, 0x1008};
  Site.LandingPadVA = 0x2000;
  Table.CallSites = {Site};

  HighStmt Retry, Loop;
  Retry.Kind = StmtKind::Continue;
  Retry.Addr = 0x1028;
  Loop.Kind = StmtKind::While;
  Loop.Cond = HighExpr::makeConst(1, 1);
  Loop.Body = {conditional(0x1004, 0x1020),
               result(0x1010, local(1)),
               assign(0x1020, 1, 29),
               assign(0x1024, 0, 0),
               Retry,
               result(0x2000, HighExpr::makeConst(99, 8)),
               assign(0x2010, 1, 31)};
  F.Body = {assign(0x1000, 1, 7), Loop};
  auto Run = [](HighFunc &G) {
    return recoverHighSourceRegions(G, {}, {0x2010});
  };
  auto G = F;
  ASSERT_TRUE(Run(G));
  ASSERT_TRUE(gotoTargets(G.Body).empty());
  ASSERT_EQ(G.Body.size(), 2u);
  ASSERT_EQ(G.Body.back().Kind, StmtKind::While);
  const auto &Body = G.Body.back().Body;
  ASSERT_GE(Body.size(), 3u);
  EXPECT_EQ(Body[Body.size() - 3].Kind, StmtKind::Continue);
  EXPECT_EQ(Body[Body.size() - 2].Addr, 0x2000u);
  EXPECT_EQ(Body.back().Addr, 0x2010u);
  EXPECT_EQ(execute(G, 0), 7u);
  // The retry skips both pads and must not replay the initializer.
  EXPECT_EQ(execute(G, 256), 29u);

  // Both paths initialize the loop. A retry must not repeat either
  // initialization, and no path may fall through to a handler.
  HighFunc Init = F;
  Init.Body = {assign(0x1000, 1, 7), conditional(0x1001, 0x1003),
               assign(0x1002, 1, 11), assign(0x1003, 2, 1), Loop};
  Init.Body.back().Body[2].Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), local(2));
  auto Separate = Init;
  ASSERT_TRUE(Run(Separate));
  EXPECT_TRUE(gotoTargets(Separate.Body).empty());
  EXPECT_EQ(execute(Separate, 0), 11u);
  EXPECT_EQ(execute(Separate, 256), 8u);

  // A handler entering the prologue prevents the second rewrite,
  // but does not block recovery of the independent loop.
  Init.Body.back().Body.back() = jump(0x2010, 0x1002);
  ASSERT_TRUE(Run(Init));
  EXPECT_EQ(gotoTargets(Init.Body), (std::set<va_t>{0x1002, 0x1003}));
  ASSERT_TRUE(buildHighRegionGraph(Init).Diagnostics.Complete);
  ASSERT_FALSE(Init.Body.back().Body.empty());
  const auto Handler = Init.Body.back().Body.back();
  ASSERT_EQ(Handler.Addr, 0x2010u);
  ASSERT_EQ(Handler.Kind, StmtKind::Goto);
  // Start the interpreter at the handler, whose target is at top level.
  Init.Body.insert(Init.Body.begin(), Handler);
  EXPECT_EQ(execute(Init, 0, true), 11u);

  auto Reject = [&](auto Edit) {
    HighFunc H = F;
    Edit(H);
    const auto Before = gotoTargets(H.Body);
    EXPECT_FALSE(Run(H));
    EXPECT_EQ(gotoTargets(H.Body), Before);
  };
  Reject([](auto &H) { H.Body.back().Body[4] = jump(0x1028, 0x2000); });
  Reject([](auto &H) { H.Body.back().Body[4].Kind = StmtKind::Nop; });
  Reject([](auto &H) { H.Body.back().Body[4].Kind = StmtKind::Break; });
  Reject([](auto &H) { H.Body.back().Body.back() = jump(0x2010, 0x1020); });
  Reject([](auto &H) { H.Body.back().Body[2] = jump(0x1020, 0x1000); });
  Reject([](auto &H) {
    H.Body.back().Body.back() = jump(0x2010, 0x1000);
    H.Body.insert(H.Body.begin() + 1, conditional(0x1002, 0x1020));
  });

  // The prologue may skip the test. Entering at the top instead would
  // return 7. Replaying the prologue after the retry would also return 7.
  HighFunc Shortcut = F;
  Shortcut.Body.insert(Shortcut.Body.begin() + 1, conditional(0x1002, 0x1020));
  Shortcut.Body.back().Body.front().Cond =
      HighExpr::makeUnary(NdOp::BOOL_NOT, local(1));
  ASSERT_TRUE(Run(Shortcut));
  EXPECT_TRUE(gotoTargets(Shortcut.Body).empty());
  EXPECT_EQ(execute(Shortcut, 0), 7u);
  EXPECT_EQ(execute(Shortcut, 256), 29u);

  // A single, unconditional entry skips the retry work. Keep the
  // initializer outside the loop. On the first trip there is no value
  // for the retry assignment to read, not even a placeholder zero.
  HighFunc Direct = F;
  Direct.Body.insert(Direct.Body.begin() + 1, jump(0x1002, 0x1004));
  auto &Steps = Direct.Body.back().Body;
  auto Copy = assign(0x1040, 1, 0);
  Copy.Val = local(2);
  Steps.insert(Steps.begin(), Copy);
  Steps[1].Body.front().Addr = 0x1008;
  Steps[3] = assign(0x1020, 2, 0);
  Steps[3].Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
  Steps[4].Val =
      HighExpr::makeBinop(NdOp::INT_SUB, local(0), HighExpr::makeConst(1, 8));
  Steps.back() = result(0x2010, HighExpr::makeConst(31, 8));
  auto Rotated = Direct;
  ASSERT_TRUE(Run(Rotated));
  ASSERT_TRUE(gotoTargets(Rotated.Body).empty());
  ASSERT_EQ(Rotated.Body.size(), 2u);
  EXPECT_EQ(Rotated.Body.front().Addr, 0x1000u);
  for (unsigned N : {0u, 1u, 7u, 64u})
    EXPECT_EQ(execute(Rotated, N), 7u + N);

  // The bypass itself can also be a distinct entry. Its address must
  // not disappear if a branch still names it.
  auto Named = Direct;
  Named.Body.insert(Named.Body.begin() + 1, conditional(0x1001, 0x1002));
  const auto NamedTargets = gotoTargets(Named.Body);
  EXPECT_FALSE(Run(Named));
  EXPECT_EQ(gotoTargets(Named.Body), NamedTargets);

  // An incoming edge from a handler still needs the original header.
  Steps.back() = assign(0x2010, 1, 31);
  const auto Targets = gotoTargets(Direct.Body);
  EXPECT_FALSE(Run(Direct));
  EXPECT_EQ(gotoTargets(Direct.Body), Targets);

  // An unchanged suffix can have an out-of-line action. The first
  // instruction and its wrapper refer to the same entry, not two pads.
  HighStmt Try;
  Try.Kind = StmtKind::ItaniumTry;
  Try.Addr = 0x2000;
  Try.Body = {Loop.Body[5]};
  auto &Clause = Try.EHClauses.emplace_back();
  Clause.Kind = HighEHClauseKind::ItaniumCatch;
  Clause.HandlerVA = 0x2010;
  Try.EHClauseBodies.emplace_back();
  F.StructuredExceptionRegions = 1;
  F.Body.back().Body[5] = Try;
  G = F;
  ASSERT_TRUE(Run(G));
  ASSERT_TRUE(gotoTargets(G.Body).empty());
  ASSERT_EQ(G.Body.size(), 2u);
  const auto &Tail = G.Body.back().Body;
  ASSERT_GE(Tail.size(), 2u);
  const auto &Protected = Tail[Tail.size() - 2];
  EXPECT_EQ(Protected.Kind, StmtKind::ItaniumTry);
  ASSERT_EQ(Protected.EHClauses.size(), 1u);
  EXPECT_EQ(Protected.EHClauses.front().HandlerVA, 0x2010u);
  EXPECT_EQ(Tail.back().Addr, 0x2010u);
  Reject([](auto &H) { H.UnstructuredExceptionRegions = 1; });
  Reject([](auto &H) { H.Body.back().Body[5].EHClauseBodies.clear(); });
  Reject([](auto &H) {
    H.Body.back().Body[5].EHClauseBodies[0] = {jump(0x2008, 0x1020)};
  });
  Reject([](auto &H) { H.Body.back().Body[5].Body = {jump(0x2004, 0x1020)}; });
}

TEST(HighControlFlowSemantics, AJumpCanEnterAfterTheFirstLoopStep) {
  // A goto enters at the decrement. The first increment happens only
  // after the latch has seen a nonzero value, not on the first trip.
  auto Inc = assign(0x1020, 1, 1);
  Inc.Val = HighExpr::makeBinop(NdOp::INT_ADD, local(1), Inc.Val);
  auto Dec = assign(0x1024, 0, 1);
  Dec.Val = HighExpr::makeBinop(NdOp::INT_SUB, local(0), Dec.Val);
  HighStmt Loop;
  Loop.Kind = StmtKind::DoWhile;
  Loop.Cond = local(0);
  Loop.Body = {Inc, Dec};
  HighFunc F;
  F.Body = {assign(0x1000, 1, 7), jump(0x1004, 0x1024), Loop,
            result(0x1028, local(1))};
  HighFunc Entered = F;
  ASSERT_TRUE(recoverHighSourceRegions(Entered));
  EXPECT_TRUE(gotoTargets(Entered.Body).empty());
  for (unsigned N : {1u, 2u, 9u, 256u})
    EXPECT_EQ(execute(Entered, N), N + 6u);

  // An independent source anchor is not an empty, synthetic entry.
  F.Body[2].Addr = 0x101C;
  const auto Targets = gotoTargets(F.Body);
  EXPECT_FALSE(recoverHighSourceRegions(F));
  EXPECT_EQ(gotoTargets(F.Body), Targets);
}

TEST(HighControlFlowSemantics, PlainUnwindDoesNotIntroduceAHandlerEdge) {
  // A compiler can add a frame description to this ordinary two-way return
  // without changing a single instruction. Keep the record in both cases.
  auto Check = [](const ExceptionFunction &Frame, bool Plain) {
    HighFunc F;
    F.Entry = 0x1000;
    F.ExceptionMetadata = Frame;
    F.Body = {conditional(0x1000, 0x1020),
              result(0x1004, HighExpr::makeConst(3, 8)),
              result(0x1020, HighExpr::makeConst(7, 8))};
    EXPECT_EQ(recoverHighSourceRegions(F), Plain);
    ASSERT_TRUE(F.ExceptionMetadata);
    EXPECT_EQ(F.ExceptionMetadata->Encoding, Frame.Encoding);
    EXPECT_EQ(F.ExceptionMetadata->UnwindInfoVA, Frame.UnwindInfoVA);
    EXPECT_EQ(gotoTargets(F.Body).empty(), Plain);
    EXPECT_EQ(execute(F, 0), 3u);
    EXPECT_EQ(execute(F, 256), 7u);
  };
  ExceptionFunction Frame;
  Frame.CodeRange = {0x1000, 0x1024};
  Frame.UnwindInfoVA = 0x3000;
  Frame.Encoding = ExceptionEncoding::DwarfFDE;
  Frame.Dwarf.emplace();
  Check(Frame, true);
  Frame.Rust.emplace().Panics.push_back({0x1004, 0x5000, "panic"});
  Check(Frame, true);
  Frame.Rust->LandingPads.emplace_back().PadVA = 0x1020;
  Check(Frame, false);
  Frame.Rust->LandingPads.clear();
  Frame.Rust->UsesMSVCTables = true;
  Check(Frame, false);
  Frame.Rust.reset();
  Frame.Dwarf->LSDAVA = 0x3100;
  Check(Frame, false);
  Frame.Dwarf->LSDAVA = 0;
  Frame.Itanium.emplace();
  Check(Frame, false);
  Frame.Itanium.reset();
  Frame.ParseStatus = ExceptionParseStatus::Partial;
  Check(Frame, false);

  Frame.ParseStatus = ExceptionParseStatus::Complete;
  Frame.Dwarf.reset();
  Frame.Encoding = ExceptionEncoding::CompactUnwind;
  Frame.Compact.emplace().SemanticStatus =
      CompactUnwindSemanticStatus::Complete;
  Check(Frame, true);
  Frame.Compact->HasLSDA = true;
  Check(Frame, false);
  Frame.Compact->HasLSDA = false;
  Frame.PersonalityVA = 0x5000;
  Check(Frame, false);

  Frame.Compact.reset();
  Frame.PersonalityVA = 0;
  Frame.Encoding = ExceptionEncoding::ARMEHABICantUnwind;
  Check(Frame, false);
  Frame.ARMEHABI.emplace().Kind = ARMEHABIEntryKind::CantUnwind;
  Frame.ARMEHABI->IndexWord = 1;
  Check(Frame, true);
  Frame.HandlerDataVA = 0x3100;
  Check(Frame, false);
  Frame.HandlerDataVA = 0;
  Frame.ParseStatus = ExceptionParseStatus::Partial;
  Check(Frame, false);
}

TEST(HighControlFlowSemantics, UnprovedTransfersAreNeverInventedOrDropped) {
  HighFunc F;
  F.Body = {conditional(0x1000, 0x1020), jump(0x1004, InvalidVA),
            result(0x1020, HighExpr::makeConst(3, 8))};
  F.Body[1].LeftImageAt = 0x1060;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_EQ(gotoTargets(F.Body), std::set<va_t>{InvalidVA});
  unsigned Traps = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Goto) {
      ++Traps;
      EXPECT_EQ(S.Addr, 0x1004u);
      EXPECT_EQ(S.LeftImageAt, 0x1060u);
    }
  });
  EXPECT_EQ(Traps, 1u);
  EXPECT_FALSE(buildHighSourceFlowGraph(F).Diagnostics.Complete);
  F.Body = {conditional(0x1000, 0x1020), result(0x1024, local(0))};
  EXPECT_FALSE(recoverHighSourceRegions(F));
  F.Body = {conditional(0x1000, 0x1020), assign(0x1020, 1, 3),
            result(0x1020, local(1))};
  EXPECT_FALSE(recoverHighSourceRegions(F));
  EXPECT_EQ(gotoTargets(F.Body), std::set<va_t>{0x1020});
}

TEST(HighControlFlowSemantics, ResidualSwitchEdgesKeepSharedLabelsAndDefault) {
  HighStmt Dispatch;
  Dispatch.Kind = StmtKind::Switch;
  Dispatch.Addr = 0x1000;
  Dispatch.SwitchExpr = local(0);
  // Label order is independent of the numeric order of the case values.
  Dispatch.Cases = {{11, {}, true},
                    {1, {assign(0x1010, 1, 73), jump(0, 0x2000)}},
                    {5, {result(0x1020, HighExpr::makeConst(10, 8))}}};
  Dispatch.DefaultBody = {assign(0x1030, 1, 12)};
  HighFunc F;
  auto Tail = assign(0x2000, 2, 0);
  Tail.Val = HighExpr::makeBinop(NdOp::INT_ADD, local(1), local(0));
  F.Body = {Dispatch, Tail, result(0x2004, local(2))};
  const auto Before = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_TRUE(gotoTargets(F.Body).empty());
  ASSERT_EQ(F.Body.front().Kind, StmtKind::Switch);
  ASSERT_EQ(F.Body.front().Cases.size(), 3u);
  EXPECT_TRUE(F.Body.front().Cases[0].FallsThrough);
  EXPECT_EQ(F.Body.front().Cases[0].Value, 11u);
  for (unsigned I = 0; I < 32; ++I)
    EXPECT_EQ(execute(F, I, true), execute(Before, I, true)) << I;

  F = Before;
  F.Body.front().Cases[0].Body = {assign(0x1040, 1, 42)};
  // Only an empty label is allowed to disappear into another arm.
  EXPECT_FALSE(recoverHighSourceRegions(F));
  EXPECT_EQ(gotoTargets(F.Body), std::set<va_t>{0x2000});
}

TEST(HighControlFlowSemantics, ResidualSwitchRetrySkipsTheLatch) {
  HighStmt Dispatch;
  Dispatch.Kind = StmtKind::Switch;
  Dispatch.Addr = 0x1000;
  Dispatch.SwitchExpr = local(0);
  Dispatch.Cases = {{3, {assign(0x1010, 0, 2), jump(0, 0x1000)}},
                    {2, {assign(0x1020, 1, 6), jump(0, 0x1100)}},
                    {1, {assign(0x1030, 1, 12), jump(0, 0x1100)}}};
  Dispatch.DefaultBody = {result(0x1040, local(0))};
  auto Latch = assign(0x1100, 0, 0);
  Latch.Val = local(1);
  HighFunc F;
  F.Body = {Dispatch, Latch, jump(0x1104, 0x1000)};
  const auto Before = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_TRUE(gotoTargets(F.Body).empty());
  // Case 3 retries before local 1 has a value. A switch break instead
  // of a loop continue would read the uninitialized latch input.
  for (unsigned I = 0; I < 8; ++I)
    EXPECT_EQ(execute(F, I), execute(Before, I, true)) << I;
}

TEST(HighControlFlowSemantics, SparseReturnSwitchPreservesBothRangeBoundaries) {
  auto Arg = local(0);
  Arg->Var.Kind = MedVar::Param;
  auto Choose = [&](uint64_t Key, uint64_t Match, ExprPtr Miss) {
    auto E = HighExpr::makeBinop(
        NdOp::SELECT,
        HighExpr::makeBinop(NdOp::INT_EQUAL, Arg, HighExpr::makeConst(Key, 8)),
        HighExpr::makeConst(Match, 8));
    E->Operands.push_back(Miss);
    E->Type = Miss->Type;
    return E;
  };
  constexpr uint64_t Sign = UINT64_C(1) << 63;
  HighStmt Low;
  Low.Kind = StmtKind::Switch;
  Low.SwitchExpr = Arg;
  Low.Cases = {{0, {result(0x1010, HighExpr::makeConst(11, 8))}},
               {7, {result(0x1014, HighExpr::makeConst(4, 8))}}};
  Low.DefaultBody = {result(0x1018, HighExpr::makeConst(99, 8))};
  HighStmt Guard;
  Guard.Kind = StmtKind::If;
  Guard.Cond =
      HighExpr::makeBinop(NdOp::INT_LESS, Arg, HighExpr::makeConst(Sign, 8));
  Guard.Body = {Low};
  for (uint64_t Fallback : {99u, 100u}) {
    HighFunc F;
    F.ReturnType = NdType::makeInt(8, false);
    F.Body = {Guard,
              result(0x1030, Choose(Sign, 2,
                                    Choose(UINT64_MAX, 1,
                                           HighExpr::makeConst(Fallback, 8))))};
    const auto Before = F;
    // Different defaults denote a range decision, not isolated cases.
    EXPECT_EQ(recoverHighSourceRegions(F), Fallback == 99);
    if (Fallback == 99) {
      ASSERT_EQ(F.Body.size(), 1u);
      ASSERT_EQ(F.Body.front().Kind, StmtKind::Switch);
      EXPECT_EQ(F.Body.front().Cases.size(), 4u);
      F.Name = "lookup";
      F.Entry = 0x1000;
      F.Params.push_back({"key", Arg->Type});
      std::string Source;
      llvm::raw_string_ostream Stream(Source);
      ASSERT_TRUE(HighCEmitter().emit({F}, Stream, {}));
      EXPECT_NE(Source.find("case 7: return 4;"), std::string::npos) << Source;
      EXPECT_NE(Source.find("default: return "), std::string::npos) << Source;
    }
    for (uint64_t I : {UINT64_C(0), UINT64_C(1), UINT64_C(7), Sign - 1, Sign,
                       Sign + 1, UINT64_MAX - 1, UINT64_MAX})
      EXPECT_EQ(execute(F, I), execute(Before, I));
  }
}

HighFunc guardedPhiCopy() {
  HighFunc F;
  HighStmt Define;
  Define.Kind = StmtKind::IfElse;
  Define.Cond = local(0);
  Define.Body = {assign(0x1004, 1, 42)};
  auto Copy = assign(0x1008, 1, 0);
  Copy.Val = local(2);
  Copy.IsPhiCopy = true;
  Define.ElseBody = {Copy};
  HighStmt Use;
  Use.Kind = StmtKind::If;
  Use.Cond = local(0);
  Use.Body = {result(0x1010, local(1))};
  F.Body = {Define, Use, result(0x1014, HighExpr::makeConst(7, 8))};
  return F;
}

TEST(HighControlFlowSemantics, DeadGuardedPhiReadIsRemovedBeforeExecution) {
  auto F = guardedPhiCopy();
  EXPECT_THROW(execute(F, 0), std::runtime_error);
  ASSERT_TRUE(eliminateHighDeadPhiCopies(F));
  for (uint64_t Condition :
       {uint64_t{0}, uint64_t{1}, uint64_t{2}, ~uint64_t{0}})
    EXPECT_EQ(execute(F, Condition), Condition ? 42u : 7u);
}

TEST(HighControlFlowSemantics, RepeatedBitGuardsKeepOnlyObservedPhiInputs) {
  for (bool Shifted : {false, true}) {
    auto F = guardedPhiCopy();
    F.Body[0].Cond =
        HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(2, 8));
    auto Bits = Shifted ? HighExpr::makeBinop(NdOp::INT_RIGHT, local(0),
                                              HighExpr::makeConst(1, 8))
                        : local(0);
    F.Body[1].Cond = HighExpr::makeBinop(
        NdOp::INT_AND, Bits, HighExpr::makeConst(Shifted ? 1 : 2, 8));
    HighStmt Loop;
    Loop.Kind = StmtKind::While;
    Loop.Cond = local(3);
    Loop.Body = {assign(0x100C, 3, 0)};
    F.Body.insert(F.Body.begin() + 1, {assign(0x100A, 3, 1), Loop});
    ASSERT_TRUE(eliminateHighDeadPhiCopies(F));
    for (uint64_t Input :
         {0ULL, 1ULL, 2ULL, 3ULL, 4ULL, 6ULL, 0xffffffffffffffffULL})
      EXPECT_EQ(execute(F, Input), Input & 2 ? 42u : 7u);
  }
}

TEST(HighControlFlowSemantics, BitGuardsDoNotBorrowDifferentOrChangedBits) {
  for (unsigned Variant = 0; Variant != 6; ++Variant) {
    SCOPED_TRACE(Variant);
    auto F = guardedPhiCopy();
    F.Body[0].Cond =
        HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(2, 8));
    F.Body[1].Cond =
        HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(2, 8));
    switch (Variant) {
    case 0:
      F.Body[1].Cond->Operands[1] = HighExpr::makeConst(4, 8);
      break;
    case 1:
      F.Body.insert(F.Body.begin() + 1, assign(0x100C, 0, 2));
      break;
    case 2: {
      auto Address = std::make_shared<HighExpr>();
      Address->Kind = ExprKind::Addr;
      Address->Type = NdType::makePtr();
      Address->Operands = {local(0)};
      HighStmt Escape;
      Escape.Kind = StmtKind::Call;
      Escape.CallExpr = HighExpr::makeCall("mutate", 0x5000, {Address});
      F.Body.insert(F.Body.begin() + 1, Escape);
      break;
    }
    case 3:
      F.Body[1].Cond->Type = NdType::makeInt(1);
      break;
    case 4:
      F.Body[1].Cond->Operands[0] = HighExpr::makeBinop(
          NdOp::INT_ASHR, local(0), HighExpr::makeConst(63, 8));
      break;
    case 5:
      F.Body[1].Cond->Operands[1] = HighExpr::makeConst(3, 8);
      break;
    }
    EXPECT_FALSE(eliminateHighDeadPhiCopies(F));
  }
}

TEST(HighControlFlowSemantics, TerminalCatchKeepsAllItsObservedDefinitions) {
  for (unsigned Variant = 0; Variant != 5; ++Variant) {
    SCOPED_TRACE(Variant);
    auto F = guardedPhiCopy();
    HighStmt Handler;
    Handler.Kind = StmtKind::Call;
    Handler.CallExpr = HighExpr::makeCall("terminate", 0x5000, {});
    Handler.CallExpr->Type = NdType::makeVoid();
    Handler.CallExpr->DoesNotReturn = true;
    if (Variant < 3) {
      auto Hint = std::make_shared<SourceCallTypeHint>();
      Hint->DoesNotReturn = Variant != 2;
      Handler.CallExpr->SourceCallHint = Hint;
    } else if (Variant == 4) {
      Handler.CallExpr->CallTarget = "_ZSt9terminatev";
    }
    if (Variant == 1)
      Handler.CallExpr->Operands = {local(1)};
    HighStmt Try;
    Try.Kind = StmtKind::ItaniumTry;
    Try.Body = {F.Body[0], F.Body[1]};
    HighEHClause Clause;
    Clause.Kind = HighEHClauseKind::ItaniumCatch;
    Try.EHClauses = {Clause};
    Try.EHClauseBodies = {{Handler}};
    F.Body = {Try, F.Body[2]};
    const bool Removable = Variant == 0 || Variant == 4;
    EXPECT_EQ(eliminateHighDeadPhiCopies(F), Removable);
    // The method/export validator still refuses an exception-dependent proof.
    EXPECT_FALSE(analyzeHighSourceFlow(F, true).Complete);
    if (Removable) {
      F.Body[0].Kind = StmtKind::Block;
      F.Body[0].EHClauses.clear();
      F.Body[0].EHClauseBodies.clear();
      for (uint64_t Input : {0ULL, 1ULL, 2ULL})
        EXPECT_EQ(execute(F, Input), Input ? 42u : 7u);
    }
  }
}

TEST(HighControlFlowSemantics, OutOfLinePadsKeepTheirImplicitEntryValues) {
  auto F = guardedPhiCopy();
  F.Body.push_back(result(0x2000, local(1)));
  F.ExceptionMetadata.emplace();
  F.ExceptionMetadata->Itanium.emplace();
  ItaniumCallSite Site;
  Site.GuardedRange = {0x1000, 0x1020};
  Site.LandingPadVA = 0x2000;
  F.ExceptionMetadata->Itanium->CallSites = {Site};
  EXPECT_FALSE(eliminateHighDeadPhiCopies(F));
}

TEST(HighControlFlowSemantics, ACallWhoseResultNothingReadsStandsAlone) {
  // A function that returns nothing still ends with what its last callee left
  // in RAX, and that callee may return nothing either: the local both ways
  // joined in has no value to take once nobody reads it.
  for (unsigned Variant = 0; Variant != 4; ++Variant) {
    SCOPED_TRACE(Variant);
    auto Draw = assign(0x1004, 1, 0);
    Draw.Val = HighExpr::makeCall("draw", 0x5000, {local(2)});
    HighStmt Branch;
    Branch.Kind = StmtKind::IfElse;
    Branch.Cond = local(0);
    Branch.Body = {Draw};
    Branch.ElseBody = {assign(0x1008, 1, 0)};
    HighFunc F;
    F.Body = {assign(0x1000, 2, 5), Branch,
              result(0x1010, HighExpr::makeConst(7, 8))};
    bool Dead = true;
    switch (Variant) {
    case 1: {
      // Only a copy that nobody reads either takes the result.
      auto Copy = assign(0x100C, 3, 0);
      Copy.Val = local(1);
      Copy.IsPhiCopy = true;
      F.Body.insert(F.Body.begin() + 2, Copy);
      break;
    }
    case 2:
      F.Body.back() = result(0x1010, local(1));
      Dead = false;
      break;
    case 3: {
      auto Address = std::make_shared<HighExpr>();
      Address->Kind = ExprKind::Addr;
      Address->Type = NdType::makePtr();
      Address->Operands = {local(1)};
      HighStmt Escape;
      Escape.Kind = StmtKind::Call;
      Escape.CallExpr = HighExpr::makeCall("observe", 0x5100, {Address});
      F.Body.insert(F.Body.begin() + 2, Escape);
      Dead = false;
      break;
    }
    }
    // Dropping dead copies alone leaves every result where it is.
    auto Copies = F;
    EXPECT_EQ(eliminateHighDeadPhiCopies(Copies), Variant == 1);
    EXPECT_EQ(Copies.Body[1].Body.front().Kind, StmtKind::Assign);

    EXPECT_EQ(eliminateHighDeadResults(F), Dead);
    const HighStmt &Call = F.Body[1].Body.front();
    EXPECT_EQ(Call.Kind, Dead ? StmtKind::ExprStmt : StmtKind::Assign);
    EXPECT_EQ(bool(Call.Dst), !Dead);
    ASSERT_TRUE(Call.Val);
    EXPECT_EQ(Call.Val->CallTarget, "draw");
    // The call reads its argument as before.
    EXPECT_EQ(F.Body[0].Kind, StmtKind::Assign);
    if (Variant == 1)
      EXPECT_EQ(F.Body[2].Kind, StmtKind::Nop);
  }
}

TEST(HighControlFlowSemantics, LoopCarriedPhiCopiesNeedAnObservableRead) {
  // A branch can leave a register alone or overwrite it with a call.
  // Copies around the loop must not make the register a result by themselves.
  for (bool Read : {false, true}) {
    SCOPED_TRACE(Read);
    auto Log = assign(0x1008, 1, 0);
    Log.Val = HighExpr::makeCall("log_event", 0x5000, {local(3)});
    auto Keep = assign(0x100C, 1, 0);
    Keep.IsPhiCopy = true;
    Keep.Val = local(2);
    HighStmt Branch;
    Branch.Kind = StmtKind::IfElse;
    Branch.Cond = local(3);
    Branch.Body = {Log};
    Branch.ElseBody = {Keep};
    auto Back = assign(0x1010, 2, 0);
    Back.IsPhiCopy = true;
    Back.Val = local(1);
    HighStmt Loop;
    Loop.Kind = StmtKind::While;
    Loop.Cond = local(0);
    Loop.Body = {Branch, Back};
    HighFunc F;
    F.Body = {assign(0x1000, 2, 1), assign(0x1004, 3, 5), Loop,
              result(0x1014, Read ? local(2) : HighExpr::makeConst(0, 8))};
    EXPECT_EQ(eliminateHighDeadResults(F), !Read);
    const auto &Body = F.Body[2].Body;
    const auto &Call = Body[0].Body.front();
    EXPECT_EQ(Call.Kind, Read ? StmtKind::Assign : StmtKind::ExprStmt);
    ASSERT_TRUE(Call.Val);
    EXPECT_EQ(Call.Val->CallTarget, "log_event");
    ASSERT_EQ(Call.Val->Operands.size(), 1u);
    EXPECT_EQ(Body[0].ElseBody.front().Kind,
              Read ? StmtKind::Assign : StmtKind::Nop);
    EXPECT_EQ(Body[1].Kind, Read ? StmtKind::Assign : StmtKind::Nop);
  }
}

TEST(HighControlFlowSemantics, UnreadCarrierKeepsIntrinsicOutputs) {
  // The assignment owns the output bindings, even when its scalar carrier
  // is dead. The expression-statement form only emits the instruction.
  auto Read = assign(0x1000, 1, 0);
  Read.Val = HighExpr::makeCall("rdtsc", InvalidVA, {});
  Read.Val->IntrinsicId = Intrinsic::Rdtsc;
  Read.Val->IntrinsicOutputs = {local(2)->Var, local(3)->Var};
  HighFunc F;
  F.Body = {Read, result(0x1004, local(3))};
  EXPECT_FALSE(eliminateHighDeadResults(F));
  ASSERT_EQ(F.Body.front().Kind, StmtKind::Assign);
  EXPECT_TRUE(F.Body.front().Dst);
  ASSERT_TRUE(F.Body.front().Val);
  EXPECT_EQ(F.Body.front().Val->IntrinsicOutputs.size(), 2u);
}

TEST(HighControlFlowSemantics, DeadIntegerViewPhiCopiesPreserveEffectBarriers) {
  for (unsigned Variant = 0; Variant != 8; ++Variant) {
    SCOPED_TRACE(Variant);
    auto F = guardedPhiCopy();
    auto &Copy = F.Body[0].ElseBody[0];
    auto View = std::make_shared<HighExpr>();
    View->Kind = ExprKind::Cast;
    View->Type = View->CastTo = NdType::makeInt(8, false);
    View->Operands = {Copy.Val};
    Copy.Val = View;
    switch (Variant) {
    case 0:
      break;
    case 1:
      View->Operands[0] = HighExpr::makeCall("observe", 0x2000, {});
      View->Operands[0]->Type = NdType::makeInt(8);
      break;
    case 2:
      View->Operands[0] = HighExpr::makeLoad(local(2), NdType::makeInt(8));
      break;
    case 3:
      View->MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
      break;
    case 4:
      Copy.MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
      break;
    case 5:
      View->Type = View->CastTo = NdType::makeFloat(8);
      break;
    case 6:
      View->Type = View->CastTo = NdType::makeInt(4, false);
      break;
    case 7:
      View->IndirectTarget = HighExpr::makeConst(0x2000, 8);
      break;
    }
    EXPECT_EQ(eliminateHighDeadPhiCopies(F), Variant == 0);
    if (Variant == 0)
      for (uint64_t Input : {0ULL, 1ULL, 2ULL, 0xffffffffffffffffULL})
        EXPECT_EQ(execute(F, Input), Input ? 42u : 7u);
    else
      EXPECT_EQ(F.Body[0].ElseBody[0].Val, View);
  }
}

TEST(HighControlFlowSemantics, DeadUnknownPhiCopiesNeverDefineObservedBits) {
  for (unsigned Variant = 0; Variant != 12; ++Variant) {
    SCOPED_TRACE(Variant);
    auto F = guardedPhiCopy();
    auto &Copy = F.Body[0].ElseBody[0];
    Copy.Val = HighExpr::makeUndef(8);
    const auto Unknown = Copy.Val;
    switch (Variant) {
    case 0:
      break;
    case 1:
      F.Body[1].Cond = HighExpr::makeConst(1, 1);
      break;
    case 2:
      Copy.IsPhiCopy = false;
      break;
    case 3:
      Copy.Val = HighExpr::makeUndef(4);
      break;
    case 4:
      Unknown->Type = NdType::makeFloat(8);
      break;
    case 5:
      Unknown->MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
      break;
    case 6:
      Copy.MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
      break;
    case 7:
      Unknown->IndirectTarget = local(2);
      break;
    case 8:
      Unknown->Operands = {local(2)};
      break;
    case 9:
      Unknown->IntrinsicOutputs.push_back(local(2)->Var);
      break;
    case 10:
      Copy.Val = HighExpr::makeLoad(local(2), NdType::makeInt(8));
      break;
    case 11:
      Copy.Val = HighExpr::makeCall("observe", 0x2000, {});
      Copy.Val->Type = NdType::makeInt(8);
      break;
    }
    const auto Before = Copy.Val;
    EXPECT_EQ(eliminateHighDeadPhiCopies(F), Variant == 0);
    if (Variant == 0) {
      EXPECT_EQ(F.Body[0].ElseBody[0].Addr, 0x1008U);
      for (uint64_t Input : {0ULL, 1ULL, 2ULL, 0xffffffffffffffffULL})
        EXPECT_EQ(execute(F, Input), Input ? 42u : 7u);
    } else {
      EXPECT_EQ(F.Body[0].ElseBody[0].Val, Before);
    }
  }
}

TEST(HighControlFlowSemantics, RewrittenGuardKeepsTheReachingPhiValue) {
  auto F = guardedPhiCopy();
  F.Body.insert(F.Body.begin(), assign(0, 2, 19));
  F.Body.insert(F.Body.begin() + 2, assign(0, 0, 1));
  ASSERT_EQ(execute(F, 0), 19u);
  ASSERT_EQ(execute(F, 1), 42u);
  EXPECT_FALSE(eliminateHighDeadPhiCopies(F));
  EXPECT_EQ(execute(F, 0), 19u);
  EXPECT_EQ(execute(F, 1), 42u);
}

HighFunc relationalPhiCopy(bool Swapped, bool Inverted) {
  auto F = guardedPhiCopy();
  F.Body[0].Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), local(3));
  F.Body[1].Cond =
      HighExpr::makeBinop(Inverted ? NdOp::INT_NOTEQUAL : NdOp::INT_EQUAL,
                          local(Swapped ? 3 : 0), local(Swapped ? 0 : 3));
  if (Inverted) {
    F.Body[1].Kind = StmtKind::IfElse;
    F.Body[1].ElseBody = std::move(F.Body[1].Body);
    F.Body[1].Body.clear();
  }
  F.Body.insert(F.Body.begin(), assign(0, 3, 7));
  return F;
}

TEST(HighControlFlowSemantics, RepeatedEqualityRemovesOnlyDeadEdgeCopies) {
  for (bool Swapped : {false, true})
    for (bool Inverted : {false, true}) {
      auto F = relationalPhiCopy(Swapped, Inverted);
      EXPECT_THROW(execute(F, 0), std::runtime_error);
      ASSERT_TRUE(eliminateHighDeadPhiCopies(F));
      for (uint64_t Value :
           {uint64_t{0}, uint64_t{7}, uint64_t{19}, UINT64_MAX})
        EXPECT_EQ(execute(F, Value), Value == 7 ? 42u : 7u);
    }
}

TEST(HighControlFlowSemantics,
     BooleanEqualityNeedsNoUnrelatedScalarCopyToPruneDeadPhiRead) {
  auto F = guardedPhiCopy();
  auto Boolean = [](int Id) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.Id = Id;
    V.Size = 1;
    return HighExpr::makeVar(V);
  };
  auto Equality = [&](va_t Address, int Destination) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Addr = Address;
    S.Dst = Boolean(Destination);
    S.Val = HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), local(3));
    return S;
  };
  F.Body[0].Cond = Boolean(5);
  F.Body[1].Cond = Boolean(8);
  F.Body.insert(F.Body.begin(), assign(0x1000, 3, 7));
  F.Body.insert(F.Body.begin() + 1, Equality(0x1002, 5));
  F.Body.insert(F.Body.begin() + 3, Equality(0x100c, 8));
  EXPECT_THROW(execute(F, 0), std::runtime_error);
  ASSERT_TRUE(eliminateHighDeadPhiCopies(F));
  for (uint64_t Value : {uint64_t{0}, uint64_t{7}, uint64_t{19}})
    EXPECT_EQ(execute(F, Value), Value == 7 ? 42u : 7u);
}

HighFunc copiedBooleanEquality(bool ReassignCopy) {
  auto Copy = [](va_t Address, int Destination, int Source) {
    auto S = assign(Address, Destination, 0);
    S.Val = local(Source);
    return S;
  };
  auto Boolean = [](int Id) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.Id = Id;
    V.Size = 1;
    return HighExpr::makeVar(V);
  };
  auto Equality = [&](va_t Address, int Destination, int Left, int Right) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Addr = Address;
    S.Dst = Boolean(Destination);
    S.Val = HighExpr::makeBinop(NdOp::INT_EQUAL, local(Left), local(Right));
    return S;
  };
  HighStmt Define;
  Define.Kind = StmtKind::If;
  Define.Addr = 0x1018;
  Define.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Boolean(5));
  Define.Body = {assign(0x101c, 9, 7)};
  HighStmt Use;
  Use.Kind = StmtKind::If;
  Use.Addr = 0x1034;
  Use.Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, Boolean(8));
  Use.Body = {result(0x1038, local(9))};
  HighFunc F;
  F.Body = {assign(0x1000, 1, 1), assign(0x1004, 2, 1),      Copy(0x1008, 3, 1),
            Copy(0x100c, 4, 2),   Equality(0x1010, 5, 1, 2), Define};
  if (ReassignCopy)
    F.Body.push_back(assign(0x1020, 3, 2));
  F.Body.insert(F.Body.end(), {Copy(0x1024, 6, 3), Copy(0x1028, 7, 4),
                               Equality(0x102c, 8, 6, 7), Use,
                               result(0x103c, HighExpr::makeConst(0, 8))});
  return F;
}

TEST(HighControlFlowSemantics, BooleanEqualitySurvivesDominatingScalarCopies) {
  auto F = copiedBooleanEquality(false);
  const auto Report = analyzeHighSourceFlow(F, true);
  EXPECT_TRUE(Report.Complete);
  EXPECT_TRUE(Report.Items.empty());
}

TEST(HighControlFlowSemantics, EntrySelectorsAreKnownBeforeGuardRefinement) {
  // The parameter is read only by a switch, so branch predicates never
  // register it. Refining the later boolean guards still queries its writes.
  for (bool ReassignCopy : {false, true}) {
    SCOPED_TRACE(ReassignCopy);
    auto F = copiedBooleanEquality(ReassignCopy);
    MedVar Parameter;
    Parameter.Kind = MedVar::Param;
    Parameter.Id = 0;
    Parameter.Size = 8;
    HighStmt Switch;
    Switch.Kind = StmtKind::Switch;
    Switch.Addr = 0x100;
    Switch.SwitchExpr = HighExpr::makeVar(Parameter);
    Switch.Cases.push_back({0, {assign(0x104, 20, 1)}});
    F.Body.insert(F.Body.begin(), std::move(Switch));

    const auto Report = analyzeHighSourceFlow(F, true);
    ASSERT_TRUE(Report.Complete);
    EXPECT_EQ(Report.Items.empty(), !ReassignCopy);
    if (!ReassignCopy)
      for (uint64_t Input : {uint64_t{0}, uint64_t{1}, UINT64_MAX})
        EXPECT_EQ(execute(F, Input), 0u);
  }
}

TEST(HighControlFlowSemantics,
     BooleanEqualitySurvivesIdenticalCopiesOnBothBranchArms) {
  auto F = copiedBooleanEquality(false);
  HighStmt Branch;
  Branch.Kind = StmtKind::IfElse;
  MedVar Parameter;
  Parameter.Kind = MedVar::Param;
  Parameter.Size = 8;
  Branch.Cond = HighExpr::makeVar(Parameter);
  Branch.Body = {F.Body[2], F.Body[3]};
  Branch.ElseBody = {F.Body[2], F.Body[3]};
  F.Body.erase(F.Body.begin() + 2, F.Body.begin() + 4);
  F.Body.insert(F.Body.begin() + 2, std::move(Branch));

  const auto Report = analyzeHighSourceFlow(F, true);
  EXPECT_TRUE(Report.Complete);
  EXPECT_TRUE(Report.Items.empty())
      << (Report.Items.empty() ? "" : Report.Items.front().Reason);
  for (uint64_t Choice : {uint64_t{0}, uint64_t{1}})
    EXPECT_EQ(execute(F, Choice), 0u);

  // The alias proof must not cross a join when one path never writes it.
  F.Body[2].ElseBody.pop_back();
  const auto MissingCopy = analyzeHighSourceFlow(F, true);
  EXPECT_TRUE(MissingCopy.Complete);
  EXPECT_FALSE(MissingCopy.Items.empty());
}

HighFunc mergedCopyEquality() {
  auto F = copiedBooleanEquality(false);
  MedVar Parameter;
  Parameter.Kind = MedVar::Param;
  Parameter.Id = 0;
  Parameter.Size = 8;
  const auto Input = HighExpr::makeVar(Parameter);
  F.Body[0].Val = Input;
  const auto Copy = [](va_t Address, int Destination, int Source) {
    auto S = assign(Address, Destination, 0);
    S.Val = local(Source);
    return S;
  };
  HighStmt Branch;
  Branch.Kind = StmtKind::IfElse;
  Branch.Addr = 0x1006;
  Branch.Cond = Input;
  Branch.Body = {Copy(0x2000, 10, 1), Copy(0x2004, 3, 10)};
  Branch.ElseBody = {Copy(0x2010, 11, 1), Copy(0x2014, 3, 11)};
  F.Body[2] = std::move(Branch);
  return F;
}

TEST(HighControlFlowSemantics, DistinctBranchCopiesShareOneDominatingRoot) {
  const auto F = mergedCopyEquality();
  const auto Report = analyzeHighSourceFlow(F, true);
  ASSERT_TRUE(Report.Complete);
  ASSERT_TRUE(Report.Items.empty())
      << (Report.Items.empty() ? "" : Report.Items.front().Reason);
  for (uint64_t Input : {0ULL, 1ULL, 2ULL, 7ULL, 0xffffffffULL,
                         0x8000000000000000ULL, 0xffffffffffffffffULL})
    EXPECT_EQ(execute(F, Input), Input == 1 ? 0u : 7u);
}

TEST(HighControlFlowSemantics, CopyViewsPreserveOnlyFullWidthIntegerBits) {
  for (unsigned Variant = 0; Variant != 9; ++Variant) {
    SCOPED_TRACE(Variant);
    auto F = mergedCopyEquality();
    auto &Copy = F.Body[2].ElseBody.back();
    auto View = std::make_shared<HighExpr>();
    View->Kind = ExprKind::Cast;
    View->Type = View->CastTo = NdType::makeInt(8, false);
    View->Operands = {Copy.Val};
    Copy.Val = View;
    switch (Variant) {
    case 0:
      break;
    case 1:
      View->Type = View->CastTo = NdType::makeInt(4, false);
      break;
    case 2:
      View->Type = View->CastTo = NdType::makeInt(16, false);
      break;
    case 3:
      View->Type = View->CastTo = NdType::makePtr();
      break;
    case 4:
      View->Type = View->CastTo = NdType::makeFloat(8);
      break;
    case 5:
      View->MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
      break;
    case 6:
      View->IndirectTarget = HighExpr::makeConst(0x1000, 8);
      break;
    case 7:
      View->CastTo = NdType::makeInt(8, true);
      break;
    case 8:
      View->Operands.push_back(HighExpr::makeConst(0, 8));
      break;
    }
    const auto Report = analyzeHighSourceFlow(F, true);
    EXPECT_TRUE(Report.Complete);
    EXPECT_EQ(Report.Items.empty(), Variant == 0);
    if (Variant == 0)
      for (uint64_t Input : {0ULL, 1ULL, 0xffffffffULL, 0x8000000000000000ULL,
                             0xffffffffffffffffULL})
        EXPECT_EQ(execute(F, Input), Input == 1 ? 0u : 7u);
  }
}

TEST(HighControlFlowSemantics, FullWidthCopySignednessKeepsEqualityBits) {
  auto F = mergedCopyEquality();
  walkStmts(F.Body, [&](HighStmt &S) {
    forEachExpr(S, [&](const ExprPtr &Root) {
      std::vector<ExprPtr> Pending{Root};
      std::set<const HighExpr *> Seen;
      while (!Pending.empty()) {
        const auto E = Pending.back();
        Pending.pop_back();
        if (!E || !Seen.insert(E.get()).second)
          continue;
        if (E->Kind == ExprKind::Var && E->Var.Kind == MedVar::Temp &&
            E->Var.Id == 3)
          E->Type = NdType::makeInt(8, false);
        E->forEachChildExpr(
            [&](const ExprPtr &Child) { Pending.push_back(Child); });
      }
    });
  });
  const auto Report = analyzeHighSourceFlow(F, true);
  EXPECT_TRUE(Report.Complete);
  EXPECT_TRUE(Report.Items.empty());
  for (uint64_t Input :
       {0ULL, 1ULL, 0x8000000000000000ULL, 0xffffffffffffffffULL})
    EXPECT_EQ(execute(F, Input), Input == 1 ? 0u : 7u);
}

TEST(HighControlFlowSemantics, PartitionBudgetRetainsAnAffordableGuardSubset) {
  for (bool OverwriteGuard : {false, true}) {
    SCOPED_TRACE(OverwriteGuard);
    auto F = mergedCopyEquality();
    MedVar Parameter;
    Parameter.Kind = MedVar::Param;
    Parameter.Id = 0;
    Parameter.Size = 8;
    std::vector<HighStmt> Noise;
    for (unsigned I = 0; I < 8; ++I) {
      auto Definition = assign(0x3000 + I * 4, 20 + I, 0);
      Definition.Val =
          HighExpr::makeBinop(NdOp::INT_AND, HighExpr::makeVar(Parameter),
                              HighExpr::makeConst(uint64_t{1} << I, 8));
      F.Body.insert(F.Body.begin(), Definition);
    }
    for (unsigned Pass = 0; Pass != 2; ++Pass)
      for (unsigned I = 0; I != 8; ++I) {
        HighStmt Test;
        Test.Kind = StmtKind::If;
        Test.Addr = 0x3100 + Pass * 32 + I * 4;
        Test.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL,
                                        local(20 + (Pass ? 7 - I : I)),
                                        HighExpr::makeConst(0, 8));
        Noise.push_back(Test);
      }
    F.Body.insert(F.Body.end() - 2, Noise.begin(), Noise.end());
    if (OverwriteGuard) {
      auto Rewrite = assign(0x3200, 8, 0);
      Rewrite.Dst->Type = NdType::makeInt(1, false);
      Rewrite.Dst->Var.Size = 1;
      Rewrite.Val = HighExpr::makeConst(0, 1);
      F.Body.insert(F.Body.end() - 2, Rewrite);
      EXPECT_THROW(execute(F, 1), std::runtime_error);
    }
    const auto Report = analyzeHighSourceFlow(F, true);
    EXPECT_TRUE(Report.Complete);
    EXPECT_EQ(Report.Items.empty(), !OverwriteGuard)
        << (Report.Items.empty() ? "" : Report.Items.front().Reason);
    if (!OverwriteGuard)
      for (uint64_t Input = 0; Input != 256; ++Input)
        EXPECT_EQ(execute(F, Input), Input == 1 ? 0u : 7u);
  }
}

TEST(HighControlFlowSemantics, MergedCopyRootsNeedEveryDefinitionAndPath) {
  for (unsigned Variant = 0; Variant != 6; ++Variant) {
    SCOPED_TRACE(Variant);
    auto F = mergedCopyEquality();
    auto &Branch = F.Body[2];
    switch (Variant) {
    case 0:
      // One edge carries a different stable root.
      Branch.ElseBody[0].Val = local(2);
      break;
    case 1:
      // One edge reads its alias before that alias has a definition.
      Branch.ElseBody.erase(Branch.ElseBody.begin());
      break;
    case 2:
      // A write to the original after the snapshot invalidates the relation.
      F.Body.insert(F.Body.begin() + 4, assign(0x2020, 1, 2));
      break;
    case 3:
      // The merged local is not defined on one incoming path.
      Branch.ElseBody.pop_back();
      break;
    case 4:
      // A cyclic copy graph supplies no stable root.
      Branch.ElseBody[0].Val = local(3);
      break;
    case 5:
      // A later conflicting write must not borrow the earlier alias fact.
      F.Body.insert(F.Body.begin() + 6, assign(0x2020, 3, 2));
      break;
    }
    const auto Report = analyzeHighSourceFlow(F, true);
    EXPECT_TRUE(Report.Complete);
    EXPECT_FALSE(Report.Items.empty());
  }
}

TEST(HighControlFlowSemantics, ReassignedScalarCopyInvalidatesEquality) {
  auto F = copiedBooleanEquality(true);
  const auto Report = analyzeHighSourceFlow(F, true);
  EXPECT_TRUE(Report.Complete);
  ASSERT_FALSE(Report.Items.empty());
  EXPECT_EQ(Report.Items[0].Issue, HighSourceFlowIssue::DefiniteAssignment);
}

namespace {
/// A local of one byte, as structured code saves a decision in.
ExprPtr flag(int Id) {
  auto E = local(Id);
  E->Type = NdType::makeInt(1, false);
  E->Var.Size = 1;
  return E;
}
HighStmt saveFlag(va_t Address, int Id, ExprPtr Value) {
  auto S = assign(Address, Id, 0);
  S.Dst = flag(Id);
  S.Val = std::move(Value);
  return S;
}
/// Whether one bit of the function's parameter is set.
ExprPtr parameterBit(unsigned Bit) {
  MedVar Parameter;
  Parameter.Kind = MedVar::Param;
  Parameter.Id = 0;
  Parameter.Size = 8;
  return HighExpr::makeBinop(
      NdOp::INT_NOTEQUAL,
      HighExpr::makeBinop(NdOp::INT_AND, HighExpr::makeVar(Parameter),
                          HighExpr::makeConst(uint64_t{1} << Bit, 8)),
      HighExpr::makeConst(0, 8));
}
HighStmt choose(va_t Address, ExprPtr Condition, std::vector<HighStmt> Yes,
                std::vector<HighStmt> No = {}) {
  HighStmt S;
  S.Kind = No.empty() ? StmtKind::If : StmtKind::IfElse;
  S.Addr = Address;
  S.Cond = std::move(Condition);
  S.Body = std::move(Yes);
  S.ElseBody = std::move(No);
  return S;
}
} // namespace

// Three ways meet, each saves which it was in a flag, and a test of the flag
// then reads a local that some of the ways define. Every combination of what
// they save is accepted exactly when no input reads the local undefined.
TEST(HighControlFlowSemantics, AFlagWrittenOnEveryWayTellsWhichWasTaken) {
  constexpr unsigned Inputs = 16, Ways = 3, Forms = 5;
  const auto Saved = [](unsigned Form) -> ExprPtr {
    switch (Form) {
    case 0:
      return HighExpr::makeConst(0, 1);
    case 1:
      return HighExpr::makeConst(1, 1);
    case 2:
      return flag(6);
    case 3:
      return HighExpr::makeUnary(NdOp::BOOL_NOT, flag(6));
    default:
      return parameterBit(3);
    }
  };
  unsigned Accepted = 0, Refused = 0;
  for (unsigned Case = 0; Case != Forms * Forms * Forms * 16; ++Case) {
    unsigned Rest = Case;
    std::array<std::vector<HighStmt>, Ways> Arms;
    for (unsigned Way = 0; Way != Ways; ++Way, Rest /= Forms)
      Arms[Way].push_back(
          saveFlag(0x1100 + Way * 0x100, 5, Saved(Rest % Forms)));
    for (unsigned Way = 0; Way != Ways; ++Way, Rest /= 2)
      if (Rest % 2)
        Arms[Way].push_back(assign(0x1110 + Way * 0x100, 9, Way + 7));
    auto Test = flag(5);
    if (Rest % 2)
      Test = HighExpr::makeUnary(NdOp::BOOL_NOT, Test);
    HighFunc F;
    F.Body = {choose(0x1000, parameterBit(2),
                     {saveFlag(0x1004, 6, HighExpr::makeConst(1, 1))},
                     {saveFlag(0x1008, 6, HighExpr::makeConst(0, 1))}),
              choose(0x1010, parameterBit(0), Arms[0],
                     {choose(0x1014, parameterBit(1), Arms[1], Arms[2])}),
              choose(0x2000, Test, {result(0x2004, local(9))}),
              result(0x2008, HighExpr::makeConst(0, 8))};
    bool ReadsUndefined = false;
    for (uint64_t Input = 0; Input != Inputs; ++Input)
      try {
        execute(F, Input);
      } catch (const std::runtime_error &) {
        ReadsUndefined = true;
      }
    const auto Report = analyzeHighSourceFlow(F, true);
    ASSERT_TRUE(Report.Complete);
    ASSERT_EQ(Report.Items.empty(), !ReadsUndefined) << Case;
    ++(ReadsUndefined ? Refused : Accepted);
  }
  EXPECT_GT(Accepted, 0u);
  EXPECT_GT(Refused, 0u);
}

// The number a flag is given counts as the flag's own bytes hold it.
TEST(HighControlFlowSemantics, AFlagHoldsOnlyTheLowByteOfANumber) {
  for (const uint64_t Number : {uint64_t{0x100}, uint64_t{0x101}}) {
    HighFunc F;
    F.Body = {choose(0x1000, parameterBit(0),
                     {saveFlag(0x1004, 5, HighExpr::makeConst(Number, 1))},
                     {saveFlag(0x1008, 5, HighExpr::makeConst(0, 1)),
                      assign(0x100c, 9, 7)}),
              choose(0x1010, flag(5), {result(0x1014, local(8))}),
              result(0x1018, local(9))};
    const auto Report = analyzeHighSourceFlow(F, true);
    ASSERT_TRUE(Report.Complete);
    // Either the first test reads local 8, which nothing defines, or the last
    // return is reached from the way that leaves local 9 undefined.
    ASSERT_EQ(Report.Items.size(), 1u);
    EXPECT_EQ(Report.Items[0].StatementAddress,
              Number == 0x100 ? 0x1018u : 0x1014u);
  }
}

// A saved comparison tells how its operands compared when it was stored. It
// says nothing of an operand that is assigned before the saved value is read.
TEST(HighControlFlowSemantics, ASavedComparisonEndsWithAWriteOfItsOperand) {
  for (const bool Reassign : {false, true}) {
    SCOPED_TRACE(Reassign);
    MedVar Parameter;
    Parameter.Kind = MedVar::Param;
    Parameter.Id = 0;
    Parameter.Size = 8;
    const auto Equal = [] {
      return HighExpr::makeBinop(NdOp::INT_EQUAL, local(1), local(2));
    };
    auto Operand = assign(0x1000, 1, 0);
    Operand.Val = HighExpr::makeVar(Parameter);
    HighFunc F;
    F.Body = {Operand, assign(0x1004, 2, 1), saveFlag(0x1008, 5, Equal())};
    if (Reassign)
      F.Body.push_back(assign(0x100c, 1, 3));
    F.Body.push_back(choose(0x1010,
                            HighExpr::makeUnary(NdOp::BOOL_NOT, flag(5)),
                            {assign(0x1014, 9, 7)}));
    F.Body.push_back(saveFlag(0x1018, 6, Equal()));
    F.Body.push_back(choose(0x101c,
                            HighExpr::makeUnary(NdOp::BOOL_NOT, flag(6)),
                            {result(0x1020, local(9))}));
    F.Body.push_back(result(0x1024, HighExpr::makeConst(0, 8)));
    const auto Report = analyzeHighSourceFlow(F, true);
    ASSERT_TRUE(Report.Complete);
    EXPECT_EQ(Report.Items.empty(), !Reassign);
    if (Reassign)
      EXPECT_THROW(execute(F, 1), std::runtime_error);
    else
      EXPECT_EQ(execute(F, 1), 0u);
  }
}

// In P = (P == 0), the assignment itself changes the operand. Testing the
// saved boolean and comparing the new P with zero take opposite branches.
TEST(HighControlFlowSemantics, AComparisonMayOverwriteItsOwnOperand) {
  MedVar Parameter;
  Parameter.Kind = MedVar::Param;
  Parameter.Id = 0;
  Parameter.Size = 1;
  const auto P = HighExpr::makeVar(Parameter, NdType::makeInt(1, false));
  const auto IsZero = [&] {
    return HighExpr::makeBinop(NdOp::INT_EQUAL, P, HighExpr::makeConst(0, 1));
  };
  HighStmt Save;
  Save.Kind = StmtKind::Assign;
  Save.Addr = 0x1000;
  Save.Dst = P;
  Save.Val = IsZero();
  HighFunc F;
  F.Body = {Save, choose(0x1004, P, {assign(0x1008, 9, 7)}),
            choose(0x100c, IsZero(), {result(0x1010, local(9))}),
            result(0x1014, HighExpr::makeConst(0, 8))};
  EXPECT_EQ(execute(F, 0), 0u);
  EXPECT_THROW(execute(F, 1), std::runtime_error);
  const auto Report = analyzeHighSourceFlow(F, true);
  ASSERT_TRUE(Report.Complete);
  ASSERT_EQ(Report.Items.size(), 1u);
  EXPECT_EQ(Report.Items[0].Issue, HighSourceFlowIssue::DefiniteAssignment);
  EXPECT_EQ(Report.Items[0].StatementAddress, 0x1010u);
}

TEST(HighControlFlowSemantics, SourceFlowSharedSwitchLabelsReachTheirBody) {
  MedVar Selector;
  Selector.Kind = MedVar::Param;
  Selector.Size = 8;
  HighStmt Dispatch;
  Dispatch.Kind = StmtKind::Switch;
  Dispatch.Addr = 0x1000;
  Dispatch.SwitchExpr = HighExpr::makeVar(Selector);
  Dispatch.Cases = {{0, {}, true}, {1, {}, true}, {2, {assign(0x1010, 1, 7)}}};
  HighStmt Break;
  Break.Kind = StmtKind::Break;
  Break.Addr = 0x1014;
  Dispatch.Cases.back().Body.push_back(Break);
  Dispatch.DefaultBody = {result(0x1020, HighExpr::makeConst(99, 8))};
  HighFunc F;
  F.Body = {Dispatch, result(0x1030, local(1))};
  for (uint64_t Value : {0, 1, 2, 3})
    EXPECT_EQ(execute(F, Value), Value < 3 ? 7U : 99U);
  auto Flow = analyzeHighSourceFlow(F, true);
  ASSERT_TRUE(Flow.Complete);
  EXPECT_TRUE(Flow.Items.empty());
  F.Body[0].Cases[0].FallsThrough = false;
  Flow = analyzeHighSourceFlow(F, true);
  ASSERT_TRUE(Flow.Complete);
  ASSERT_FALSE(Flow.Items.empty());
  EXPECT_EQ(Flow.Items.front().Issue, HighSourceFlowIssue::DefiniteAssignment);
}

TEST(HighControlFlowSemantics, SourceFlowFallingCaseKeepsEffectsAndDefault) {
  HighStmt Dispatch;
  Dispatch.Kind = StmtKind::Switch;
  Dispatch.Addr = 0x1000;
  Dispatch.SwitchExpr = HighExpr::makeConst(0, 8);
  Dispatch.Cases = {{0, {assign(0x1010, 1, 7)}, true}, {1, {}, true}};
  Dispatch.DefaultBody = {result(0x1020, local(1))};
  HighFunc F;
  F.Body = {Dispatch, result(0x1030, local(2))};
  auto Flow = analyzeHighSourceFlow(F, true);
  ASSERT_TRUE(Flow.Complete);
  EXPECT_TRUE(Flow.Items.empty());
  const auto Graph = buildHighSourceFlowGraph(F);
  ASSERT_TRUE(Graph.Diagnostics.Complete);
  auto Definition = std::find_if(
      Graph.Nodes.begin(), Graph.Nodes.end(), [](const auto &Node) {
        return Node.Statement && Node.Statement->Addr == 0x1010;
      });
  ASSERT_NE(Definition, Graph.Nodes.end());
  ASSERT_EQ(Definition->Successors.size(), 1U);
  const auto &Next = Graph.Nodes[Definition->Successors.front()];
  ASSERT_TRUE(Next.Statement);
  EXPECT_EQ(Next.Statement->Addr, 0x1020U);
  // An explicit break bypasses the falling case and default, even when the
  // case's FallsThrough flag remains set. The follow reads undefined v2.
  HighStmt Break;
  Break.Kind = StmtKind::Break;
  Break.Addr = 0x1014;
  F.Body[0].Cases[0].Body.push_back(Break);
  Flow = analyzeHighSourceFlow(F, true);
  ASSERT_TRUE(Flow.Complete);
  ASSERT_FALSE(Flow.Items.empty());
  EXPECT_EQ(Flow.Items.front().Issue, HighSourceFlowIssue::DefiniteAssignment);
  // Entering default directly cannot borrow the earlier case's definition.
  F.Body[0].Cases[0].Body.pop_back();
  F.Body[0].SwitchExpr = HighExpr::makeConst(99, 8);
  Flow = analyzeHighSourceFlow(F, true);
  ASSERT_TRUE(Flow.Complete);
  ASSERT_FALSE(Flow.Items.empty());
  EXPECT_EQ(Flow.Items.front().Issue, HighSourceFlowIssue::DefiniteAssignment);
}

TEST(HighControlFlowSemantics, EitherEqualityOperandWriteInvalidatesTheFact) {
  for (unsigned Operand : {0U, 3U})
    for (bool Swapped : {false, true}) {
      auto F = relationalPhiCopy(Swapped, false);
      F.Body.insert(F.Body.begin() + 2, assign(0, Operand, Operand ? 0 : 7));
      F.Body.insert(F.Body.begin(), assign(0, 2, 19));
      const auto Before = execute(F, 0);
      ASSERT_EQ(Before, 19u);
      EXPECT_FALSE(eliminateHighDeadPhiCopies(F));
      EXPECT_EQ(execute(F, 0), Before);
    }
}

TEST(HighControlFlowSemantics, EscapedEqualityOperandsDoNotCarryFacts) {
  for (unsigned Operand : {0U, 3U}) {
    auto F = relationalPhiCopy(false, false);
    auto Address = std::make_shared<HighExpr>();
    Address->Kind = ExprKind::Addr;
    Address->Type = NdType::makePtr();
    Address->Operands = {local(Operand)};
    HighStmt Escape;
    Escape.Kind = StmtKind::Call;
    Escape.CallExpr = HighExpr::makeCall("mutate", 0x5000, {Address});
    F.Body.insert(F.Body.begin() + 2, Escape);
    EXPECT_FALSE(eliminateHighDeadPhiCopies(F));
  }
}

TEST(HighControlFlowSemantics, EqualityFactsRequireConsistentWidths) {
  auto F = relationalPhiCopy(false, false);
  for (auto &Operand : F.Body[2].Cond->Operands) {
    Operand->Type = NdType::makeInt(4);
    Operand->Var.Size = 4;
  }
  EXPECT_FALSE(eliminateHighDeadPhiCopies(F));
}

TEST(HighControlFlowSemantics, EqualityViewsCannotHideNarrowingOrPromotion) {
  for (unsigned Bytes : {1U, 2U, 4U}) {
    auto F = relationalPhiCopy(false, false);
    auto View = std::make_shared<HighExpr>();
    View->Kind = ExprKind::Cast;
    View->Type = View->CastTo = NdType::makeInt(Bytes, false);
    View->Operands = {F.Body[2].Cond->Operands[0]};
    F.Body[2].Cond->Operands[0] = View;
    EXPECT_FALSE(eliminateHighDeadPhiCopies(F));
    if (Bytes < 4) {
      // Even an equal-width cast changes C's integer promotion of a negative
      // byte or short. It cannot borrow a signed comparison's edge fact.
      for (unsigned Statement : {1U, 2U})
        for (auto &Operand : F.Body[Statement].Cond->Operands) {
          auto Base =
              Operand->Kind == ExprKind::Cast ? Operand->Operands[0] : Operand;
          Base->Type = NdType::makeInt(Bytes);
          Base->Var.Size = Bytes;
        }
      EXPECT_FALSE(eliminateHighDeadPhiCopies(F));
    }
  }
}

ExprPtr byteSlice(ExprPtr Base, unsigned Offset, unsigned Size) {
  auto Slice = HighExpr::makeBinop(NdOp::SUBBYTES, std::move(Base),
                                   HighExpr::makeConst(Offset, 4));
  Slice->Type = NdType::makeInt(Size, false);
  return Slice;
}

TEST(HighControlFlowSemantics, TerminalPhiCopiesKeepTheResultViewAndSource) {
  auto Make = [](bool Slice) {
    auto Copy = assign(0x108, 1, 0);
    Copy.IsPhiCopy = true;
    Copy.Val = local(0);
    auto Read = local(1);
    if (Slice) {
      Copy.Dst->Type = NdType::makeInt(4, false);
      Copy.Dst->Var.Size = 4;
      Copy.Val = byteSlice(Copy.Val, 0, 4);
      Read = byteSlice(Read, 0, 4);
    }
    HighFunc F;
    F.ReturnType = Read->Type;
    F.Body = {std::move(Copy), result(0, Read)};
    return F;
  };
  for (bool Slice : {false, true}) {
    auto F = Make(Slice);
    const auto Before = F;
    ASSERT_TRUE(recoverHighSourceRegions(F));
    ASSERT_EQ(F.Body.size(), 1u);
    EXPECT_EQ(F.Body.back().Kind, StmtKind::Return);
    EXPECT_EQ(F.Body.back().sourceAddress(), 0x108u);
    for (uint64_t V : {0ULL, 1ULL, 0x200000001ULL, 0xffffffffffffffffULL})
      EXPECT_EQ(execute(F, V, true), execute(Before, V, true));
    EXPECT_FALSE(recoverHighSourceRegions(F));
  }

  // The same SSA number does not guarantee the same printed value.
  auto Check = [&](auto Change) {
    auto F = Make(true);
    Change(F.Body[0], F.Body[1]);
    EXPECT_FALSE(recoverHighSourceRegions(F));
    EXPECT_EQ(F.Body.size(), 2u);
  };
  Check([](auto &C, auto &) { C.Dst->Var.RenameTag = 7; });
  Check([](auto &, auto &R) { R.RetVal = byteSlice(local(1), 4, 4); });
  Check([](auto &, auto &R) { R.Addr = 0x10c; });
  Check([](auto &C, auto &) { C.KeepsName = true; });
  Check([](auto &C, auto &) { C.Val = local(0); });
  Check([](auto &C, auto &) { C.IsPhiCopy = false; });
  Check([](auto &C, auto &) { C.Dst->Var.Size = 2; });
  Check([](auto &, auto &R) { R.RetVal->Operands[0]->Var.Size = 2; });
}

TEST(HighControlFlowSemantics, FinalCopyChainNeedsOnlyOnePass) {
  HighFunc F;
  auto A = assign(0x100, 1, 0);
  A.Val = local(0);
  A.IsPhiCopy = true;
  auto B = assign(0, 2, 0);
  B.Val = local(1);
  B.IsPhiCopy = true;
  F.ReturnType = A.Dst->Type;
  F.Body = {A, B, result(0, local(2))};
  const auto Before = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_FALSE(recoverHighSourceRegions(F));
  ASSERT_EQ(F.Body.size(), 1u);
  EXPECT_EQ(F.Body.back().sourceAddress(), 0x100u);
  EXPECT_EQ(execute(F, 0x100000001ULL, true),
            execute(Before, 0x100000001ULL, true));

  // An independent entry address is not a second spelling of the return.
  B.NonEntryInstruction = 0x104;
  F.Body = {A, B, result(0, local(2))};
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_FALSE(recoverHighSourceRegions(F));
  ASSERT_EQ(F.Body.size(), 2u);
  EXPECT_EQ(F.Body[0].sourceAddress(), 0x100u);
  EXPECT_EQ(F.Body[1].sourceAddress(), 0x104u);
  EXPECT_EQ(F.Body[1].Addr, 0u);
}

ExprPtr concatenate(ExprPtr High, ExprPtr Low) {
  const auto Bytes = High->Type->Size + Low->Type->Size;
  auto Joined =
      HighExpr::makeBinop(NdOp::CONCAT, std::move(High), std::move(Low));
  Joined->Type = NdType::makeInt(Bytes, false);
  return Joined;
}

TEST(HighControlFlowSemantics, FlagTestsOfOneCompareMergeIntoOneOrder) {
  // `cmp edi, 8; ja` reads !CF && !ZF: `!(x < 8) && !(x - 8 == 0)`, which is
  // `8 < x`.  Its negation `x < 8 || x - 8 == 0` is `x <= 8`.  Two different
  // values must stay two tests.
  auto view = [](ExprPtr Base) { return byteSlice(std::move(Base), 0, 4); };
  auto c32 = [](uint64_t V) { return HighExpr::makeConst(V, 4); };
  auto cmp = [](NdOp Op, ExprPtr A, ExprPtr B) {
    auto E = HighExpr::makeBinop(Op, std::move(A), std::move(B));
    E->Type = NdType::makeInt(1, false);
    return E;
  };
  auto logical = [](NdOp Op, ExprPtr A, ExprPtr B) {
    auto E = HighExpr::makeBinop(Op, std::move(A), std::move(B));
    E->Type = NdType::makeInt(1, false);
    return E;
  };
  auto difference = [&](ExprPtr X) {
    auto E = HighExpr::makeBinop(NdOp::INT_SUB, std::move(X), c32(8));
    E->Type = NdType::makeInt(4, false);
    return E;
  };
  auto negate = [](ExprPtr E) {
    auto N = HighExpr::makeUnary(NdOp::BOOL_NOT, std::move(E));
    N->Type = NdType::makeInt(1, false);
    return N;
  };
  for (unsigned Case = 0; Case != 3; ++Case) {
    SCOPED_TRACE(Case);
    const bool Above = Case != 1;
    ExprPtr Other = Case == 2 ? view(local(1)) : view(local(0));
    ExprPtr Cond =
        Above ? logical(NdOp::BOOL_AND,
                        negate(cmp(NdOp::INT_LESS, view(local(0)), c32(8))),
                        negate(cmp(NdOp::INT_EQUAL, difference(Other), c32(0))))
              : logical(NdOp::BOOL_OR,
                        cmp(NdOp::INT_LESS, view(local(0)), c32(8)),
                        cmp(NdOp::INT_EQUAL, difference(Other), c32(0)));
    HighFunc F;
    F.Body = {result(0, Cond)};
    const std::vector<uint64_t> Inputs{0, 7, 8, 9, 0xffffffff, 0x100000008};
    std::vector<std::optional<uint64_t>> Expected;
    if (Case != 2)
      for (uint64_t Input : Inputs)
        Expected.push_back(execute(F, Input));
    simplifyAllExprs(F.Body);
    const ExprPtr &Root = F.Body[0].RetVal;
    if (Case == 2) {
      EXPECT_EQ(Root->Op, NdOp::BOOL_AND);
      continue;
    }
    EXPECT_EQ(Root->Op, Above ? NdOp::INT_LESS : NdOp::INT_LESSEQUAL);
    for (size_t I = 0; I != Inputs.size(); ++I)
      EXPECT_EQ(execute(F, Inputs[I]), Expected[I]) << Inputs[I];
  }
}

namespace {
HighStmt returning(uint64_t Value) {
  HighStmt S;
  S.Kind = StmtKind::Return;
  S.RetVal = HighExpr::makeConst(Value, 8);
  return S;
}

SwitchCase caseOf(uint64_t Value, std::vector<HighStmt> Body) {
  SwitchCase C;
  C.Value = Value;
  C.Body = std::move(Body);
  return C;
}

HighStmt dispatch(std::vector<SwitchCase> Cases,
                  std::vector<HighStmt> Default) {
  HighStmt S;
  S.Kind = StmtKind::Switch;
  S.Addr = 0x1010;
  S.SwitchExpr = local(0);
  S.SwitchExpr->Type = NdType::makeInt(8, false);
  S.Cases = std::move(Cases);
  S.DefaultBody = std::move(Default);
  return S;
}
} // namespace

TEST(HighControlFlowSemantics, SwitchTailMovesToItsOnlyExit) {
  // `switch (x) { case 1: return 10; case 2: break; default: return 30; }
  // return 20;` reaches the return after the switch only through case 2.
  HighStmt Break;
  Break.Kind = StmtKind::Break;
  for (bool ImplicitExit : {false, true}) {
    SCOPED_TRACE(ImplicitExit);
    HighFunc F;
    std::vector<HighStmt> Two;
    if (!ImplicitExit)
      Two.push_back(Break);
    else
      Two.push_back(assign(0x1020, 5, 1));
    F.Body = {
        dispatch({caseOf(1, {returning(10)}), caseOf(2, Two)}, {returning(30)}),
        returning(20)};
    std::vector<std::optional<uint64_t>> Expected;
    for (uint64_t X : {1, 2, 3})
      Expected.push_back(execute(F, X));
    EXPECT_TRUE(moveSwitchTailsToTheirExit(F.Body));
    ASSERT_EQ(F.Body.size(), 1U);
    for (uint64_t X : {1, 2, 3})
      EXPECT_EQ(execute(F, X), Expected[X - 1]) << X;
  }
  // A second way out keeps the tail where it is.
  HighFunc F;
  F.Body = {dispatch({caseOf(1, {Break}), caseOf(2, {Break})}, {returning(30)}),
            returning(20)};
  EXPECT_FALSE(moveSwitchTailsToTheirExit(F.Body));
}

TEST(HighControlFlowSemantics, SwitchAbsorbsTheRangeCheckItsDefaultRepeats) {
  // `if (x - 10 <= 2) { switch (x) { case 10..12; default: return 9; } }
  // return 9;`: a value failing the check matches no case and takes the
  // default anyway.  A check that excludes a label must stay.
  auto guarded = [&](uint64_t Bound, uint64_t LastLabel) {
    auto Offset = HighExpr::makeBinop(NdOp::INT_SUB, local(0),
                                      HighExpr::makeConst(10, 8));
    Offset->Type = NdType::makeInt(8, false);
    auto Check = HighExpr::makeBinop(NdOp::INT_LESSEQUAL, Offset,
                                     HighExpr::makeConst(Bound, 8));
    Check->Type = NdType::makeInt(1, false);
    HighStmt Guard;
    Guard.Kind = StmtKind::If;
    Guard.Addr = 0x1000;
    Guard.Cond = Check;
    Guard.Body = {
        dispatch({caseOf(10, {returning(1)}), caseOf(11, {returning(2)}),
                  caseOf(LastLabel, {returning(3)})},
                 {returning(9)})};
    HighFunc F;
    F.Body = {Guard, returning(9)};
    return F;
  };
  HighFunc F = guarded(2, 12);
  std::vector<std::optional<uint64_t>> Expected;
  const std::vector<uint64_t> Inputs{0, 9, 10, 11, 12, 13, UINT64_MAX};
  for (uint64_t X : Inputs)
    Expected.push_back(execute(F, X));
  EXPECT_TRUE(absorbSwitchRangeGuards(F.Body));
  ASSERT_FALSE(F.Body.empty());
  EXPECT_EQ(F.Body.back().Kind, StmtKind::Switch);
  for (size_t I = 0; I < Inputs.size(); ++I)
    EXPECT_EQ(execute(F, Inputs[I]), Expected[I]) << Inputs[I];

  HighFunc Narrow = guarded(1, 12);
  EXPECT_FALSE(absorbSwitchRangeGuards(Narrow.Body));

  // A case that leaves the switch still needs the code after it, so the
  // default's copy goes and unmatched values fall out to that code.
  HighFunc Leaving = guarded(2, 12);
  HighStmt &Inner = Leaving.Body[0].Body[0];
  Inner.Cases[1].Body = {assign(0x1030, 5, 7)};
  Expected.clear();
  for (uint64_t X : Inputs)
    Expected.push_back(execute(Leaving, X));
  EXPECT_TRUE(absorbSwitchRangeGuards(Leaving.Body));
  // The guard's label stays as an empty anchor before the switch.
  ASSERT_EQ(Leaving.Body.size(), 3U);
  EXPECT_EQ(Leaving.Body[1].Kind, StmtKind::Switch);
  EXPECT_TRUE(Leaving.Body[1].DefaultBody.empty());
  for (size_t I = 0; I < Inputs.size(); ++I)
    EXPECT_EQ(execute(Leaving, Inputs[I]), Expected[I]) << Inputs[I];

  // A default that only jumps to the code after the guard drops the jump.
  HighFunc Jumping = guarded(2, 12);
  Jumping.Body[1].Addr = 0x1040;
  HighStmt Jump;
  Jump.Kind = StmtKind::Goto;
  Jump.GotoTarget = 0x1040;
  Jumping.Body[0].Body[0].DefaultBody = {Jump};
  Expected.clear();
  for (uint64_t X : Inputs)
    Expected.push_back(execute(Jumping, X));
  EXPECT_TRUE(absorbSwitchRangeGuards(Jumping.Body));
  ASSERT_EQ(Jumping.Body.size(), 3U);
  EXPECT_TRUE(Jumping.Body[1].DefaultBody.empty());
  for (size_t I = 0; I < Inputs.size(); ++I)
    EXPECT_EQ(execute(Jumping, Inputs[I]), Expected[I]) << Inputs[I];
}

TEST(HighControlFlowSemantics, RangeFailuresCanLeaveASparseSwitchDirectly) {
  // A branch over a table and the holes in that table both reach the
  // continuation. An address-only block records the start of the dispatch.
  auto guarded = [] {
    HighStmt Label, Leave, Guard;
    Label.Kind = StmtKind::Block;
    Label.Addr = 0x1008;
    Leave.Kind = StmtKind::Break;
    Guard.Kind = StmtKind::If;
    Guard.Addr = 0x1000;
    Guard.Cond = HighExpr::makeBinop(NdOp::INT_LESSEQUAL, local(0),
                                     HighExpr::makeConst(5, 8));
    Guard.Cond->Type = NdType::makeInt(1, false);
    Guard.Body = {Label, dispatch({caseOf(1, {returning(12)}),
                                   caseOf(5, {returning(23)})},
                                  {Leave})};
    HighFunc F;
    F.Body = {Guard, returning(42)};
    return F;
  };
  for (bool ExplicitBreak : {false, true}) {
    HighFunc F = guarded();
    if (!ExplicitBreak)
      F.Body[0].Body.back().DefaultBody.clear();
    const uint64_t Inputs[] = {0, 1, 2, 4, 5, 6, UINT64_MAX};
    for (uint64_t X : Inputs)
      ASSERT_EQ(execute(F, X), X == 1 ? 12U : X == 5 ? 23U : 42U);
    ASSERT_TRUE(absorbSwitchRangeGuards(F.Body));
    ASSERT_GE(F.Body.size(), 2U);
    EXPECT_EQ(F.Body[F.Body.size() - 2].Kind, StmtKind::Switch);
    for (uint64_t X : Inputs)
      EXPECT_EQ(execute(F, X), X == 1 ? 12U : X == 5 ? 23U : 42U) << X;
    EXPECT_FALSE(absorbSwitchRangeGuards(F.Body));
  }
  HighFunc F = guarded();
  EXPECT_FALSE(absorbSwitchRangeGuards(F.Body, {0x1008}));
  EXPECT_FALSE(absorbSwitchRangeGuards(F.Body, {0x1010}));
  F.Body[0].Body.front().Body.push_back(assign(0x100C, 0, 5));
  EXPECT_FALSE(absorbSwitchRangeGuards(F.Body));
  F = guarded();
  F.Body[0].Body.back().Cases.back().Value = 6;
  EXPECT_FALSE(absorbSwitchRangeGuards(F.Body));
  F = guarded();
  F.Body[0].Body.back().DefaultBody = {returning(7)};
  EXPECT_FALSE(absorbSwitchRangeGuards(F.Body));
  F = guarded();
  F.Body[0].Cond->Operands[0] = local(1);
  EXPECT_FALSE(absorbSwitchRangeGuards(F.Body));
}

TEST(HighControlFlowSemantics, DefaultWordIdentitiesPreserveBitsWithoutSearch) {
  for (unsigned Bytes : {1u, 2u, 4u, 8u})
    for (bool Signed : {false, true})
      for (NdOp Outer :
           {NdOp::INT_AND, NdOp::INT_OR, NdOp::INT_XOR, NdOp::INT_SUB})
        for (bool Nested : {false, true}) {
          if (Nested && Outer != NdOp::INT_AND && Outer != NdOp::INT_OR)
            continue;
          SCOPED_TRACE(testing::Message() << Bytes << ':' << Signed << ':'
                                          << int(Outer) << ':' << Nested);
          auto X = local(0);
          X->Var.Size = Bytes;
          X->Type = NdType::makeInt(Bytes, Signed);
          auto Y = HighExpr::makeConst(0xA5, Bytes);
          Y->Type = X->Type;
          ExprPtr Other = X;
          if (Nested) {
            Other = HighExpr::makeBinop(
                Outer == NdOp::INT_AND ? NdOp::INT_OR : NdOp::INT_AND, Y, X);
            Other->Type = X->Type;
          }
          auto Root = HighExpr::makeBinop(Outer, Other, X);
          Root->Type = X->Type;
          HighFunc F;
          F.Body = {result(0, Root)};
          const uint64_t Mask =
              Bytes == 8 ? UINT64_MAX : (uint64_t(1) << (Bytes * 8)) - 1;
          const std::vector<uint64_t> Inputs = {
              0, 1, Mask, Mask >> 1, UINT64_C(0xABCD0123EF457689) & Mask};
          std::vector<std::optional<uint64_t>> Expected;
          for (auto Input : Inputs)
            Expected.push_back(execute(F, Input));
          EXPECT_TRUE(simplifyAllExprs(F.Body));
          EXPECT_TRUE(F.Body[0].RetVal->Kind == ExprKind::Var ||
                      F.Body[0].RetVal->Kind == ExprKind::Const);
          for (size_t I = 0; I < Inputs.size(); ++I)
            EXPECT_EQ(execute(F, Inputs[I]), Expected[I]);
        }
}

TEST(HighControlFlowSemantics,
     DefaultMixedWordIdentitiesPreserveModularResults) {
  for (unsigned Bytes : {1u, 2u, 4u, 8u})
    for (bool Sum : {false, true})
      for (bool Reversed : {false, true}) {
        SCOPED_TRACE(testing::Message()
                     << Bytes << ':' << Sum << ':' << Reversed);
        const uint64_t Mask =
            Bytes == 8 ? UINT64_MAX : (uint64_t(1) << (Bytes * 8)) - 1;
        for (uint64_t Constant :
             {uint64_t(0), uint64_t(0xA5), Mask, Mask >> 1}) {
          auto X = local(0);
          X->Var.Size = Bytes;
          X->Type = NdType::makeInt(Bytes, false);
          auto Y = HighExpr::makeConst(Constant, Bytes);
          Y->Type = X->Type;
          auto A = HighExpr::makeBinop(NdOp::INT_OR, X, Y);
          auto B =
              HighExpr::makeBinop(Sum ? NdOp::INT_AND : NdOp::INT_XOR, Y, X);
          A->Type = B->Type = X->Type;
          auto Root = HighExpr::makeBinop(Sum ? NdOp::INT_ADD : NdOp::INT_AND,
                                          Reversed ? B : A, Reversed ? A : B);
          Root->Type = X->Type;
          HighFunc F;
          F.Body = {result(0, Root)};
          EXPECT_TRUE(simplifyAllExprs(F.Body));
          // An inner AND by zero may fold before the paired identity runs.
          if (Constant)
            EXPECT_EQ(F.Body[0].RetVal->Op,
                      Sum ? NdOp::INT_ADD : NdOp::INT_XOR);
          for (uint64_t Input = 0; Input < 256; ++Input) {
            const uint64_t XValue =
                (Input * UINT64_C(0x0101010101010101)) & Mask;
            const uint64_t Expected =
                Sum ? XValue + Constant : XValue ^ Constant;
            ASSERT_TRUE(execute(F, XValue).has_value());
            EXPECT_EQ(*execute(F, XValue) & Mask, Expected & Mask);
          }
        }
      }
}

TEST(HighControlFlowSemantics, DefaultAdderAndPartitionIdentitiesHold) {
  // (a ^ b) + 2 * (a & b) is a + b, however the doubling is spelled, and
  // (a | b) less (a & b) or (a ^ b) is a ^ b or a & b, modulo the width.
  enum Form { Shifted, Added, Multiplied, Premultiplied, OrLessAnd, OrLessXor };
  for (unsigned Bytes : {1u, 2u, 4u, 8u})
    for (Form Shape :
         {Shifted, Added, Multiplied, Premultiplied, OrLessAnd, OrLessXor})
      for (bool Reversed : {false, true}) {
        const bool Difference = Shape == OrLessAnd || Shape == OrLessXor;
        if (Difference && Reversed)
          continue;
        SCOPED_TRACE(testing::Message()
                     << Bytes << ':' << int(Shape) << ':' << Reversed);
        const uint64_t Mask =
            Bytes == 8 ? UINT64_MAX : (uint64_t(1) << (Bytes * 8)) - 1;
        const uint64_t Constant = 0xA5;
        auto X = local(0);
        X->Var.Size = Bytes;
        X->Type = NdType::makeInt(Bytes, false);
        auto Y = HighExpr::makeConst(Constant, Bytes);
        Y->Type = X->Type;
        auto Typed = [&](ExprPtr V) {
          V->Type = X->Type;
          return V;
        };
        auto Literal = [&](uint64_t Value) {
          return Typed(HighExpr::makeConst(Value, Bytes));
        };
        auto Both = Typed(HighExpr::makeBinop(NdOp::INT_AND, Y, X));
        ExprPtr Root;
        NdOp Folded = NdOp::INT_ADD;
        uint64_t (*Expected)(uint64_t, uint64_t) = [](uint64_t A, uint64_t B) {
          return A + B;
        };
        if (Difference) {
          auto Either = Typed(HighExpr::makeBinop(NdOp::INT_OR, X, Y));
          auto Part = Typed(HighExpr::makeBinop(
              Shape == OrLessAnd ? NdOp::INT_AND : NdOp::INT_XOR, Y, X));
          Root = Typed(HighExpr::makeBinop(NdOp::INT_SUB, Either, Part));
          Folded = Shape == OrLessAnd ? NdOp::INT_XOR : NdOp::INT_AND;
          Expected = Shape == OrLessAnd
                         ? +[](uint64_t A, uint64_t B) { return A ^ B; }
                         : +[](uint64_t A, uint64_t B) { return A & B; };
        } else {
          ExprPtr Carries =
              Shape == Shifted
                  ? HighExpr::makeBinop(NdOp::INT_LEFT, Both, Literal(1))
              : Shape == Added ? HighExpr::makeBinop(NdOp::INT_ADD, Both, Both)
              : Shape == Multiplied
                  ? HighExpr::makeBinop(NdOp::INT_MULT, Both, Literal(2))
                  : HighExpr::makeBinop(NdOp::INT_MULT, Literal(2), Both);
          Typed(Carries);
          auto Sum = Typed(HighExpr::makeBinop(NdOp::INT_XOR, X, Y));
          Root =
              Typed(HighExpr::makeBinop(NdOp::INT_ADD, Reversed ? Carries : Sum,
                                        Reversed ? Sum : Carries));
        }
        HighFunc F;
        F.Body = {result(0, Root)};
        EXPECT_TRUE(simplifyAllExprs(F.Body));
        EXPECT_EQ(F.Body[0].RetVal->Op, Folded);
        for (uint64_t Input = 0; Input < 256; ++Input) {
          const uint64_t XValue = (Input * UINT64_C(0x0101010101010101)) & Mask;
          ASSERT_TRUE(execute(F, XValue).has_value());
          EXPECT_EQ(*execute(F, XValue) & Mask,
                    Expected(XValue, Constant) & Mask);
        }
      }
}

TEST(HighControlFlowSemantics, WordIdentitiesKeepObservationsAndWidths) {
  for (unsigned Case = 0; Case < 6; ++Case) {
    SCOPED_TRACE(Case);
    ExprPtr X = local(0);
    X->Type = NdType::makeInt(8, false);
    if (Case == 0)
      X = HighExpr::makeLoad(X, NdType::makeInt(8, false));
    if (Case == 1) {
      X = HighExpr::makeCall("observe", 0x4000, {X});
      X->Type = NdType::makeInt(8, false);
    }
    if (Case == 4)
      X = HighExpr::makeUndef(8);
    if (Case == 5) {
      X = HighExpr::makeBinop(NdOp::INT_ADD, X, HighExpr::makeUndef(8));
      X->Type = NdType::makeInt(8, false);
    }
    ExprPtr Y = X;
    if (Case == 2) {
      Y = std::make_shared<HighExpr>(*X);
      Y->Type = NdType::makeInt(4, false);
      Y->Var.Size = 4;
    }
    auto Root = HighExpr::makeBinop(NdOp::INT_AND, X, Y);
    Root->Type = NdType::makeInt(8, false);
    if (Case == 3)
      Root->MemoryOrdering = NdMemoryOrdering::Acquire;
    HighFunc F;
    F.Body = {result(0, Root)};
    simplifyAllExprs(F.Body);
    EXPECT_EQ(F.Body[0].RetVal->Op, NdOp::INT_AND);
  }
}

TEST(HighControlFlowSemantics,
     AdderAndPartitionIdentitiesKeepObservationsAndWidths) {
  // The same cases as above, each in (x ^ c) + ((y & c) << 1),
  // (x | c) - (y & c) and (x | c) - (y ^ c): a read with an effect, a
  // narrower view, an ordered root or an unset value keeps the expression.
  // So do (x | c) - c and (x ^ c) + c, whose right side is no pair at all.
  for (unsigned Case = 0; Case < 6; ++Case)
    for (unsigned Shape = 0; Shape < 5; ++Shape) {
      SCOPED_TRACE(testing::Message() << Case << ':' << Shape);
      const auto Word = NdType::makeInt(8, false);
      ExprPtr X = local(0);
      X->Type = Word;
      if (Case == 0)
        X = HighExpr::makeLoad(X, Word);
      if (Case == 1) {
        X = HighExpr::makeCall("observe", 0x4000, {X});
        X->Type = Word;
      }
      if (Case == 4)
        X = HighExpr::makeUndef(8);
      if (Case == 5) {
        X = HighExpr::makeBinop(NdOp::INT_ADD, X, HighExpr::makeUndef(8));
        X->Type = Word;
      }
      ExprPtr Y = X;
      if (Case == 2) {
        Y = std::make_shared<HighExpr>(*X);
        Y->Type = NdType::makeInt(4, false);
        Y->Var.Size = 4;
      }
      ExprPtr C = local(1);
      C->Type = Word;
      const auto Typed = [&](ExprPtr V) {
        V->Type = Word;
        return V;
      };
      ExprPtr Root;
      if (Shape >= 3) {
        Root = Typed(HighExpr::makeBinop(
            Shape == 3 ? NdOp::INT_SUB : NdOp::INT_ADD,
            Typed(HighExpr::makeBinop(Shape == 3 ? NdOp::INT_OR : NdOp::INT_XOR,
                                      X, C)),
            C));
      } else if (Shape == 0) {
        auto One = Typed(HighExpr::makeConst(1, 8));
        auto Carries = Typed(HighExpr::makeBinop(
            NdOp::INT_LEFT, Typed(HighExpr::makeBinop(NdOp::INT_AND, Y, C)),
            One));
        Root = Typed(HighExpr::makeBinop(
            NdOp::INT_ADD, Typed(HighExpr::makeBinop(NdOp::INT_XOR, X, C)),
            Carries));
      } else {
        Root = Typed(HighExpr::makeBinop(
            NdOp::INT_SUB, Typed(HighExpr::makeBinop(NdOp::INT_OR, X, C)),
            Typed(HighExpr::makeBinop(
                Shape == 1 ? NdOp::INT_AND : NdOp::INT_XOR, Y, C))));
      }
      if (Case == 3)
        Root->MemoryOrdering = NdMemoryOrdering::Acquire;
      HighFunc F;
      F.Body = {result(0, Root)};
      simplifyAllExprs(F.Body);
      const ExprPtr &Kept = F.Body[0].RetVal;
      const bool Sum = Shape == 0 || Shape == 4;
      ASSERT_EQ(Kept->Op, Sum ? NdOp::INT_ADD : NdOp::INT_SUB) << Kept->str();
      ASSERT_EQ(Kept->Operands.size(), 2u);
      EXPECT_EQ(Kept->Operands[0]->Op, Sum ? NdOp::INT_XOR : NdOp::INT_OR)
          << Kept->str();
    }
}

TEST(HighControlFlowSemantics, WordAbsorptionSeesThroughSameWidthCasts) {
  for (unsigned Bytes : {1u, 2u, 4u, 8u})
    for (bool Signed : {false, true})
      for (NdOp Outer : {NdOp::INT_AND, NdOp::INT_OR})
        for (bool ReverseOuter : {false, true})
          for (bool ReverseInner : {false, true}) {
            SCOPED_TRACE(testing::Message()
                         << Bytes << ':' << Signed << ':' << int(Outer) << ':'
                         << ReverseOuter << ':' << ReverseInner);
            auto X = local(0);
            X->Var.Size = Bytes;
            X->Type = NdType::makeInt(Bytes, Signed);
            const auto Cast = [&](ExprPtr Value, bool ToSigned) {
              auto View = std::make_shared<HighExpr>();
              View->Kind = ExprKind::Cast;
              View->Type = View->CastTo = NdType::makeInt(Bytes, ToSigned);
              View->Operands = {std::move(Value)};
              return View;
            };
            auto Y = HighExpr::makeBinop(NdOp::INT_ADD, X, X);
            Y->Type = X->Type;
            auto Inner = HighExpr::makeBinop(
                Outer == NdOp::INT_AND ? NdOp::INT_OR : NdOp::INT_AND,
                ReverseInner ? Y : Cast(X, !Signed),
                ReverseInner ? Cast(X, !Signed) : Y);
            Inner->Type = X->Type;
            auto Nested = Cast(Cast(Inner, !Signed), Signed);
            auto Root = HighExpr::makeBinop(Outer, ReverseOuter ? X : Nested,
                                            ReverseOuter ? Nested : X);
            Root->Type = X->Type;
            HighFunc F;
            F.Body = {result(0, Root)};
            EXPECT_TRUE(simplifyAllExprs(F.Body));
            auto Value = F.Body[0].RetVal;
            while (Value->Kind == ExprKind::Cast)
              Value = Value->Operands.at(0);
            EXPECT_EQ(Value->Kind, ExprKind::Var) << F.Body[0].RetVal->str();
            EXPECT_EQ(F.Body[0].RetVal->Type->Size, Bytes);
            EXPECT_EQ(F.Body[0].RetVal->Type->IsSigned, Signed);
            const uint64_t Mask =
                Bytes == 8 ? UINT64_MAX : (uint64_t(1) << (Bytes * 8)) - 1;
            for (uint64_t Input : {uint64_t(0), uint64_t(1), Mask, Mask >> 1,
                                   UINT64_C(0xABCD0123EF457689) & Mask})
              EXPECT_EQ(execute(F, Input), Input);
          }
}

TEST(HighControlFlowSemantics, WordAbsorptionChecksTheUnmatchedOperand) {
  // Matching x in (x & y) | x is not enough. Even if y cannot affect the
  // result, evaluating it can trap. No cast precedes the nested match here.
  for (NdOp Op : {NdOp::INT_MULT, NdOp::INT_DIV}) {
    SCOPED_TRACE(static_cast<unsigned>(Op));
    auto X = local(0), A = local(1), B = local(2);
    X->Type = A->Type = B->Type = NdType::makeInt(8, false);
    auto Y = HighExpr::makeBinop(Op, A, B);
    auto Inner = HighExpr::makeBinop(NdOp::INT_AND, X, Y);
    auto Root = HighExpr::makeBinop(NdOp::INT_OR, Inner, X);
    Y->Type = Inner->Type = Root->Type = X->Type;
    HighFunc F;
    F.Body = {result(0, Root)};
    simplifyAllExprs(F.Body);
    EXPECT_EQ(F.Body[0].RetVal, Op == NdOp::INT_MULT ? X : Root);
    if (Op == NdOp::INT_DIV) {
      EXPECT_EQ(Root->Operands.at(0), Inner);
      EXPECT_EQ(Inner->Operands.at(1), Y);
    }
  }
}

TEST(HighControlFlowSemantics, CastAbsorptionKeepsWidthChangesAndObservations) {
  for (unsigned Mode = 0; Mode < 6; ++Mode) {
    SCOPED_TRACE(Mode);
    auto X = local(0);
    X->Type = NdType::makeInt(8, false);
    ExprPtr Observed = X;
    if (Mode == 1)
      Observed = HighExpr::makeLoad(X, X->Type);
    if (Mode == 2) {
      Observed = HighExpr::makeCall("observe", 0x4000, {X});
      Observed->Type = X->Type;
    }
    if (Mode == 3)
      Observed = HighExpr::makeUndef(8);
    auto Inner = HighExpr::makeBinop(NdOp::INT_AND, Observed, X);
    Inner->Type = X->Type;
    auto View = std::make_shared<HighExpr>();
    View->Kind = ExprKind::Cast;
    View->Type = View->CastTo = NdType::makeInt(Mode == 0 ? 4 : 8, true);
    View->Operands = {Inner};
    if (Mode == 4)
      View->MemoryOrdering = NdMemoryOrdering::Acquire;
    if (Mode == 5)
      View->CastTo = NdType::makePtr(X->Type);
    auto Root = HighExpr::makeBinop(NdOp::INT_OR, View, X);
    Root->Type = X->Type;
    HighFunc F;
    F.Body = {result(0, Root)};
    simplifyAllExprs(F.Body);
    EXPECT_EQ(F.Body[0].RetVal->Kind, ExprKind::BinOp);
    EXPECT_EQ(F.Body[0].RetVal->Op, NdOp::INT_OR);
  }
}

TEST(HighControlFlowSemantics, WordOffsetsCombineAtTheirDeclaredWidth) {
  for (unsigned Bytes : {1u, 2u, 4u, 8u})
    for (bool Signed : {false, true})
      for (bool SubtractInner : {false, true})
        for (bool SubtractOuter : {false, true})
          for (bool ReverseAddends : {false, true}) {
            SCOPED_TRACE(testing::Message()
                         << Bytes << ':' << Signed << ':' << SubtractInner
                         << ':' << SubtractOuter << ':' << ReverseAddends);
            const uint64_t Mask =
                Bytes == 8 ? UINT64_MAX : (uint64_t(1) << (Bytes * 8)) - 1;
            auto X = local(0);
            X->Var.Size = Bytes;
            X->Type = NdType::makeInt(Bytes, Signed);
            const auto Constant = [&](uint64_t Value) {
              auto C = HighExpr::makeConst(Value & Mask, Bytes,
                                           ConstantAddressProvenance::Scalar);
              C->Type = X->Type;
              return C;
            };
            const uint64_t A = Mask - 7, B = 19;
            auto Inner = HighExpr::makeBinop(
                SubtractInner ? NdOp::INT_SUB : NdOp::INT_ADD,
                ReverseAddends && !SubtractInner ? Constant(A) : X,
                ReverseAddends && !SubtractInner ? X : Constant(A));
            Inner->Type = X->Type;
            auto View = std::make_shared<HighExpr>();
            View->Kind = ExprKind::Cast;
            View->Type = View->CastTo = NdType::makeInt(Bytes, !Signed);
            View->Operands = {Inner};
            auto Root = HighExpr::makeBinop(
                SubtractOuter ? NdOp::INT_SUB : NdOp::INT_ADD,
                ReverseAddends && !SubtractOuter ? Constant(B) : View,
                ReverseAddends && !SubtractOuter ? View : Constant(B));
            Root->Type = X->Type;
            HighFunc F;
            F.Body = {result(0, Root)};
            EXPECT_TRUE(simplifyAllExprs(F.Body));
            auto Value = F.Body[0].RetVal;
            ASSERT_EQ(Value->Kind, ExprKind::BinOp) << Value->str();
            ASSERT_EQ(Value->Operands.size(), 2u);
            EXPECT_EQ(Value->Operands[0]->Kind, ExprKind::Var) << Value->str();
            EXPECT_EQ(Value->Operands[1]->Kind, ExprKind::Const)
                << Value->str();
            EXPECT_EQ(Value->Type->Size, Bytes);
            EXPECT_EQ(Value->Type->IsSigned, Signed);
            const uint64_t Offset = (SubtractInner ? uint64_t(0) - A : A) +
                                    (SubtractOuter ? uint64_t(0) - B : B);
            for (uint64_t Input : {uint64_t(0), uint64_t(1), Mask, Mask >> 1}) {
              const auto Actual = execute(F, Input);
              ASSERT_TRUE(Actual.has_value());
              EXPECT_EQ(*Actual & Mask, (Input + Offset) & Mask);
            }
          }
}

TEST(HighControlFlowSemantics, WordOffsetsKeepAddressIdentityAndWidths) {
  for (unsigned Mode = 0; Mode < 6; ++Mode) {
    SCOPED_TRACE(Mode);
    auto X = local(0);
    X->Type = NdType::makeInt(8, false);
    auto A = HighExpr::makeConst(19, 8, ConstantAddressProvenance::Scalar);
    auto B = HighExpr::makeConst(7, 8, ConstantAddressProvenance::Scalar);
    if (Mode == 0 || Mode == 4)
      A->ConstProvenance = ConstantAddressProvenance::Address;
    if (Mode == 1 || Mode == 5)
      B->ConstProvenance = ConstantAddressProvenance::Address;
    if (Mode == 4)
      A->ConstVal = UINT64_C(0xFFFFF80012345000);
    if (Mode == 5)
      B->ConstVal = UINT64_C(0xFFFFF80012345000);
    auto Inner = HighExpr::makeBinop(Mode == 3 ? NdOp::INT_SUB : NdOp::INT_ADD,
                                     Mode == 3 ? A : X, Mode == 3 ? X : A);
    Inner->Type = X->Type;
    auto View = std::make_shared<HighExpr>();
    View->Kind = ExprKind::Cast;
    View->Type = View->CastTo = NdType::makeInt(Mode == 2 ? 4 : 8, false);
    View->Operands = {Inner};
    auto Root = HighExpr::makeBinop(NdOp::INT_ADD, View, B);
    Root->Type = X->Type;
    HighFunc F;
    F.Body = {result(0, Root)};
    simplifyAllExprs(F.Body);
    EXPECT_EQ(F.Body[0].RetVal, Root);
    EXPECT_EQ(Root->Op, NdOp::INT_ADD);
    EXPECT_EQ(F.Body[0].RetVal->Operands[0]->Kind, ExprKind::Cast);
    if (Mode == 4)
      EXPECT_EQ(Inner->Operands[1], A);
    if (Mode == 5)
      EXPECT_EQ(Root->Operands[1], B);
  }
}

TEST(HighControlFlowSemantics, WordOffsetsCancelWithoutChangingSignedness) {
  for (unsigned Bytes : {1u, 2u, 4u, 8u})
    for (bool Signed : {false, true})
      for (bool SubtractFirst : {false, true}) {
        SCOPED_TRACE(testing::Message()
                     << Bytes << ':' << Signed << ':' << SubtractFirst);
        auto X = local(0);
        X->Var.Size = Bytes;
        X->Type = NdType::makeInt(Bytes, Signed);
        auto C =
            HighExpr::makeConst(0xA5, Bytes, ConstantAddressProvenance::Scalar);
        C->Type = X->Type;
        auto Inner = HighExpr::makeBinop(
            SubtractFirst ? NdOp::INT_SUB : NdOp::INT_ADD, X, C);
        Inner->Type = X->Type;
        auto Root = HighExpr::makeBinop(
            SubtractFirst ? NdOp::INT_ADD : NdOp::INT_SUB, Inner, C);
        Root->Type = X->Type;
        HighFunc F;
        F.Body = {result(0, Root)};
        EXPECT_TRUE(simplifyAllExprs(F.Body));
        EXPECT_EQ(F.Body[0].RetVal, X);
      }
}

TEST(HighControlFlowSemantics, NegativeOffsetSpellingKeepsTheOperationWidth) {
  for (const auto &[Bytes, ConstantBytes] :
       {std::pair{4u, 4u}, std::pair{8u, 8u}, std::pair{8u, 4u},
        std::pair{16u, 8u}, std::pair{16u, 16u}}) {
    SCOPED_TRACE(testing::Message() << Bytes << ':' << ConstantBytes);
    auto X = local(0);
    X->Var.Size = Bytes;
    X->Type = NdType::makeInt(Bytes, false);
    auto C = HighExpr::makeConst(UINT64_MAX, ConstantBytes,
                                 ConstantAddressProvenance::Scalar);
    auto Root = HighExpr::makeBinop(NdOp::INT_ADD, X, C);
    Root->Type = X->Type;
    HighFunc F;
    F.Body = {result(0, Root)};
    simplifyAllExprs(F.Body);
    if (Bytes == ConstantBytes && Bytes <= sizeof(uint64_t)) {
      EXPECT_EQ(Root->Op, NdOp::INT_SUB);
      EXPECT_EQ(Root->Operands[1]->ConstVal, 1u);
      EXPECT_EQ(Root->Operands[1]->ConstProvenance,
                ConstantAddressProvenance::Scalar);
    } else {
      // UINT64_MAX is positive when evaluated in a 128-bit word. A narrow
      // constant also needs its original extension before a wider addition.
      EXPECT_EQ(Root->Op, NdOp::INT_ADD);
      EXPECT_EQ(Root->Operands[1], C);
    }
  }
}

TEST(HighControlFlowSemantics,
     WordComparisonCountsSharedOperandsAndRejectsUnknowns) {
  auto A = local(0);
  A->Type = NdType::makeInt(8, false);
  auto Pair = HighExpr::makeBinop(NdOp::INT_XOR, A, A);
  Pair->Type = A->Type;
  EXPECT_TRUE(canCompareIntegerTree(Pair, 3));
  EXPECT_FALSE(canCompareIntegerTree(Pair, 2));

  // A cycle cannot fit any finite expansion, even with just two nodes.
  Pair->Operands[1] = Pair;
  EXPECT_FALSE(canCompareIntegerTree(Pair, 8));
  Pair->Operands[1] = A;
  A->Var = MedVar::makeUnspecified(8, Arch::X64);
  EXPECT_FALSE(canCompareIntegerTree(Pair, 3));
  Pair->Operands[0] = Pair->Operands[1] = HighExpr::makeUndef(8);
  EXPECT_FALSE(canCompareIntegerTree(Pair, 3));
}

TEST(HighControlFlowSemantics, WordIdentitiesBoundSharedExpressionExpansion) {
  ExprPtr X = local(0);
  X->Type = NdType::makeInt(8, false);
  for (unsigned I = 0; I < 20; ++I) {
    X = HighExpr::makeBinop(NdOp::INT_ADD, X, X);
    X->Type = NdType::makeInt(8, false);
  }
  auto Root = HighExpr::makeBinop(NdOp::INT_XOR, X, X);
  Root->Type = X->Type;
  HighFunc F;
  F.Body = {result(0, Root)};
  // Few distinct nodes can expand into a huge tree. Keep it without an
  // unbounded structural comparison or an algebraic search.
  EXPECT_FALSE(simplifyAllExprs(F.Body));
  EXPECT_EQ(F.Body[0].RetVal, Root);
}

TEST(HighControlFlowSemantics, AdjacentLocalSlicesPreserveEveryBit) {
  for (unsigned Offset : {0U, 1U, 2U})
    for (unsigned Bytes : {2U, 4U, 8U}) {
      if (Offset + Bytes > 8)
        continue;
      auto Joined = byteSlice(local(0), Offset, 1);
      for (unsigned Size = 1; Size < Bytes; Size *= 2)
        Joined = concatenate(byteSlice(local(0), Offset + Size, Size), Joined);
      HighFunc F;
      F.Body = {result(0, Joined)};
      std::vector<uint64_t> Inputs{0, UINT64_MAX, UINT64_C(0x8765432101234567)};
      for (unsigned Bit = 0; Bit != 64; ++Bit)
        Inputs.push_back(uint64_t{1} << Bit);
      std::vector<std::optional<uint64_t>> Expected;
      for (auto Input : Inputs)
        Expected.push_back(execute(F, Input));
      simplifyAllExprs(F.Body);
      EXPECT_NE(F.Body[0].RetVal->Op, NdOp::CONCAT);
      EXPECT_FALSE(F.Body[0].RetVal->Type->IsSigned);
      for (size_t I = 0; I != Inputs.size(); ++I)
        EXPECT_EQ(execute(F, Inputs[I]), Expected[I]);
    }
}

TEST(HighControlFlowSemantics, AConstantBitUpdateFollowsItsSliceIntoTheWord) {
  for (auto Op : {NdOp::INT_AND, NdOp::INT_OR, NdOp::INT_XOR}) {
    for (unsigned Start : {0u, 1u, 4u, 7u}) {
      auto Byte = byteSlice(local(0), Start, 1);
      auto Whole = HighExpr::makeBinop(Op, Byte, HighExpr::makeConst(0xA5, 1));
      Whole->Type = Byte->Type;
      if (Start)
        Whole = concatenate(Whole, byteSlice(local(0), 0, Start));
      if (Start != 7)
        Whole = concatenate(byteSlice(local(0), Start + 1, 7 - Start), Whole);
      HighFunc F;
      F.Body = {result(0, Whole)};
      std::vector<uint64_t> Inputs{0, UINT64_MAX, UINT64_C(0x76543210FEDCBA98)};
      for (unsigned I = 0; I < 64; ++I)
        Inputs.push_back(uint64_t{1} << I);
      std::vector<std::optional<uint64_t>> Expected;
      for (auto Input : Inputs)
        Expected.push_back(execute(F, Input));
      simplifyAllExprs(F.Body);
      const auto &Value = F.Body.front().RetVal;
      EXPECT_EQ(Value->Op, Op) << Start;
      EXPECT_FALSE(Value->Type->IsSigned);
      for (size_t I = 0; I < Inputs.size(); ++I)
        EXPECT_EQ(execute(F, Inputs[I]), Expected[I]) << Start << " / " << I;
    }
  }
}

TEST(HighControlFlowSemantics,
     JoiningAnUpdatedSliceRequiresALocalAndAConstant) {
  for (unsigned Case = 0; Case != 5; ++Case) {
    auto High = byteSlice(local(0), 4, 4);
    auto Low = byteSlice(local(0), 0, 4);
    auto Added =
        HighExpr::makeBinop(NdOp::INT_OR, Low, HighExpr::makeConst(7, 4));
    Added->Type = Low->Type;
    if (Case == 0)
      Added->Op = NdOp::INT_ADD;
    if (Case == 1)
      Added->Operands[1] = byteSlice(local(1), 0, 4);
    if (Case == 2)
      High->Operands[0] = local(1);
    if (Case == 3)
      High->Operands[0] = Low->Operands[0] =
          HighExpr::makeLoad(local(0), NdType::makeInt(8));
    if (Case == 4)
      High->Operands[1] = HighExpr::makeConst(3, 4);
    HighFunc F;
    F.Body = {result(0, concatenate(High, Added))};
    simplifyAllExprs(F.Body);
    EXPECT_EQ(F.Body.front().RetVal->Op, NdOp::CONCAT) << Case;
  }
}

TEST(HighControlFlowSemantics, ZeroSliceTestCanSeeThroughMixedExtensions) {
  for (auto Inner : {NdOp::INT_ZEXT, NdOp::INT_SEXT})
    for (auto Outer : {NdOp::INT_ZEXT, NdOp::INT_SEXT})
      for (unsigned SourceWidth : {1u, 2u}) {
        auto Source = byteSlice(local(0), 0, SourceWidth);
        auto Mid = HighExpr::makeUnary(Inner, Source);
        Mid->Type = NdType::makeInt(4, false);
        auto Wide = HighExpr::makeUnary(Outer, Mid);
        Wide->Type = NdType::makeInt(8, false);
        auto Low = byteSlice(Wide, 0, 1);
        auto Test = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, Low,
                                        HighExpr::makeConst(0, 1));
        Test->Type = NdType::makeInt(1, false);
        HighFunc F;
        F.Body = {result(0, Test)};
        simplifyAllExprs(F.Body);
        const auto &Read = F.Body.front().RetVal->Operands.front();
        EXPECT_EQ(Read->structuralEq(*Source), SourceWidth == 1);
        for (unsigned V : {0u, 1u, 127u, 128u, 255u, 256u, 65535u})
          EXPECT_EQ(execute(F, V), (V & 255) != 0) << V;
      }
}

TEST(HighControlFlowSemantics, SliceJoiningRejectsDifferentOrObservableValues) {
  for (unsigned Case = 0; Case != 6; ++Case) {
    auto High = byteSlice(local(0), 4, 4);
    auto Low = byteSlice(local(0), 0, 4);
    if (Case == 0)
      High->Operands[1] = HighExpr::makeConst(3, 4); // Overlap.
    if (Case == 1)
      Low->Type = NdType::makeInt(2, false); // Gap.
    if (Case == 2)
      High->Operands[0] = local(1);
    if (Case == 3)
      std::swap(High, Low);
    if (Case >= 4) {
      auto Base = Case == 4 ? HighExpr::makeLoad(local(0), NdType::makeInt(8))
                            : HighExpr::makeCall("next_value", 0x4000, {});
      Base->Type = NdType::makeInt(8);
      High->Operands[0] = Low->Operands[0] = Base;
    }
    HighFunc F;
    F.Body = {result(0, concatenate(High, Low))};
    simplifyAllExprs(F.Body);
    EXPECT_EQ(F.Body[0].RetVal->Op, NdOp::CONCAT) << Case;
  }
}

TEST(HighControlFlowSemantics, AMergedCallKeepsAnInstructionOnlyIfItHadOne) {
  auto Call = [](va_t Site) {
    auto E = HighExpr::makeCall("release", 0x4000, {local(0)});
    E->CallSiteAddr = Site;
    return HighExpr::makeBinop(NdOp::INT_ADD, E, HighExpr::makeConst(1, 8));
  };
  // Copies of one statement: the same instruction stays.
  const ExprPtr Copy = Call(0x1010);
  EXPECT_EQ(withMergedCallSites(Copy, Call(0x1010)), Copy);
  // Two instructions made one call: it keeps neither, and the value the
  // other statement shared is not changed in place.
  const ExprPtr Kept = Call(0x1010);
  const ExprPtr Merged = withMergedCallSites(Kept, Call(0x1020));
  ASSERT_NE(Merged, Kept);
  EXPECT_EQ(Merged->Operands[0]->CallSiteAddr, 0U);
  EXPECT_EQ(Kept->Operands[0]->CallSiteAddr, 0x1010U);
  EXPECT_TRUE(Merged->structuralEq(*Kept));
  // A value without calls is left as it is.
  const ExprPtr Plain = local(1);
  EXPECT_EQ(withMergedCallSites(Plain, local(1)), Plain);
}

TEST(HighControlFlowSemantics,
     OptionalCallTypesKeepAbsentAndConflictingDistinct) {
  const auto Left = HighExpr::makeCall("callee", 0x4000, {local(0)});
  const auto Right = HighExpr::makeCall("callee", 0x4000, {local(0)});
  EXPECT_TRUE(Left->structuralEq(*Right));
  Left->SourceCalleeType =
      NdType::makeFunc(NdType::makeInt(8), {NdType::makeInt(8)});
  EXPECT_FALSE(Left->structuralEq(*Right));
  EXPECT_FALSE(Right->structuralEq(*Left));
  Right->SourceCalleeType =
      NdType::makeFunc(NdType::makeInt(8), {NdType::makeInt(8)});
  EXPECT_TRUE(Left->structuralEq(*Right));
  Right->SourceCalleeType =
      NdType::makeFunc(NdType::makeFloat(8), {NdType::makeInt(8)});
  EXPECT_FALSE(Left->structuralEq(*Right));
  Right->SourceCalleeType =
      NdType::makeFunc(NdType::makeInt(8), {NdType::makeFloat(8)});
  EXPECT_FALSE(Left->structuralEq(*Right));
}

TEST(HighControlFlowSemantics, AShiftByZeroIsItsOperand) {
  // AArch64's `tbz w0, #0, L` tests bit 0 as `(w0 >> 0) & 1`.
  for (const NdOp Shift : {NdOp::INT_LEFT, NdOp::INT_RIGHT, NdOp::INT_ASHR}) {
    HighFunc F;
    F.Body = {result(
        0, HighExpr::makeBinop(
               NdOp::INT_AND,
               HighExpr::makeBinop(Shift, local(0), HighExpr::makeConst(0, 8)),
               HighExpr::makeConst(1, 8)))};
    simplifyAllExprs(F.Body);
    const HighExpr &Bit = *F.Body[0].RetVal;
    ASSERT_EQ(Bit.Op, NdOp::INT_AND) << ndOpName(Shift);
    EXPECT_EQ(Bit.Operands[0]->Kind, ExprKind::Var) << ndOpName(Shift);
  }
  // A shift by a register or a nonzero amount stays.
  HighFunc F;
  F.Body = {result(0, HighExpr::makeBinop(NdOp::INT_RIGHT, local(0),
                                          HighExpr::makeConst(3, 8)))};
  simplifyAllExprs(F.Body);
  EXPECT_EQ(F.Body[0].RetVal->Op, NdOp::INT_RIGHT);
}

TEST(HighControlFlowSemantics, ADifferenceFromANarrowImmediateIsAComparison) {
  // AArch64's `cmp x0, #5` takes a word of four bytes from one of eight.
  // One with its sign bit set may stand for either of two numbers.
  for (const uint64_t Number : {uint64_t(5), uint64_t(0x80000000)}) {
    SCOPED_TRACE(Number);
    HighFunc F;
    F.Body = {result(0, HighExpr::makeBinop(
                            NdOp::INT_EQUAL,
                            HighExpr::makeBinop(NdOp::INT_SUB, local(0),
                                                HighExpr::makeConst(Number, 4)),
                            HighExpr::makeConst(0, 8)))};
    simplifyAllExprs(F.Body);
    const HighExpr &Equal = *F.Body[0].RetVal;
    ASSERT_EQ(Equal.Op, NdOp::INT_EQUAL);
    if (Number != 5) {
      EXPECT_EQ(Equal.Operands[0]->Op, NdOp::INT_SUB);
      continue;
    }
    EXPECT_EQ(Equal.Operands[0]->Kind, ExprKind::Var);
    ASSERT_EQ(Equal.Operands[1]->Kind, ExprKind::Const);
    EXPECT_EQ(Equal.Operands[1]->ConstVal, Number);
    EXPECT_EQ(Equal.Operands[1]->Type->Size, 8u);
  }
}

TEST(HighControlFlowSemantics, ATruthValueSelectingOneOrZeroIsItself) {
  // -O0 AArch64 materializes `x == 0` as `cset w8, eq; and w8, w8, #1`,
  // which reads `(x == 0 ? 1 : 0) & 1`.
  auto Select = [](ExprPtr Condition, uint64_t Then, uint64_t Else) {
    auto S = std::make_shared<HighExpr>();
    S->Kind = ExprKind::BinOp;
    S->Op = NdOp::SELECT;
    S->Type = NdType::makeInt(4);
    S->Operands = {std::move(Condition), HighExpr::makeConst(Then, 4),
                   HighExpr::makeConst(Else, 4)};
    return S;
  };
  for (const bool Inverted : {false, true}) {
    SCOPED_TRACE(Inverted);
    auto Equal = HighExpr::makeBinop(NdOp::INT_EQUAL, local(0),
                                     HighExpr::makeConst(0, 8));
    HighFunc F;
    F.Body = {result(0, HighExpr::makeBinop(
                            NdOp::INT_AND,
                            Select(Equal, Inverted ? 0 : 1, Inverted ? 1 : 0),
                            HighExpr::makeConst(1, 4)))};
    simplifyAllExprs(F.Body);
    const HighExpr &Value = *F.Body[0].RetVal;
    ASSERT_EQ(Value.Kind, ExprKind::UnaryOp);
    ASSERT_EQ(Value.Op, NdOp::INT_ZEXT);
    EXPECT_EQ(Value.Type->Size, 4u);
    const HighExpr *Truth = Value.Operands[0].get();
    if (Inverted) {
      ASSERT_EQ(Truth->Op, NdOp::BOOL_NOT);
      Truth = Truth->Operands[0].get();
    }
    EXPECT_EQ(Truth->Op, NdOp::INT_EQUAL);
  }
  // A condition that may hold another number selects as `x != 0` does, and a
  // value that may have other bits keeps its mask.
  HighFunc F;
  F.Body = {result(0, Select(local(0), 1, 0)),
            result(4, HighExpr::makeBinop(NdOp::INT_AND, local(1),
                                          HighExpr::makeConst(1, 8)))};
  simplifyAllExprs(F.Body);
  EXPECT_EQ(F.Body[0].RetVal->Op, NdOp::SELECT);
  EXPECT_EQ(F.Body[1].RetVal->Op, NdOp::INT_AND);
}

TEST(HighControlFlowSemantics, LeafSimplificationKeepsCallsAndSharedUses) {
  const auto Input = local(0);
  const auto Zero = HighExpr::makeConst(0, 8);
  auto Call = HighExpr::makeCall("indirect", 0x4000, {});
  Call->Type = NdType::makeInt(8);
  Call->IsIndirectCall = true;
  Call->IndirectTarget = HighExpr::makeLoad(local(1), NdType::makeInt(8),
                                            NdMemoryOrdering::Acquire);
  auto Kept = HighExpr::makeBinop(NdOp::INT_MULT, Call, Zero);
  auto Shared = HighExpr::makeBinop(NdOp::INT_ADD, Zero, Input);
  HighFunc F;
  F.Body = {result(0, Input), result(4, Zero),    result(8, Call),
            result(12, Kept), result(16, Shared), result(20, Shared)};
  EXPECT_TRUE(simplifyAllExprs(F.Body));
  EXPECT_EQ(F.Body[0].RetVal, Input);
  EXPECT_EQ(F.Body[1].RetVal, Zero);
  EXPECT_EQ(F.Body[2].RetVal, Call);
  EXPECT_EQ(F.Body[3].RetVal, Kept);
  EXPECT_TRUE(Kept->hasOrderedMemoryAccess());
  EXPECT_EQ(F.Body[4].RetVal, Input);
  EXPECT_EQ(F.Body[5].RetVal, Input);
  EXPECT_FALSE(simplifyAllExprs(F.Body));
}

TEST(HighControlFlowSemantics, MemoryBoundaryAncestorsMatchIndividualQueries) {
  for (const bool Atomic : {false, true}) {
    auto Memory = HighExpr::makeLoad(local(0), NdType::makeInt(8));
    if (Atomic)
      Memory->MemoryOrdering = NdMemoryOrdering::Acquire;
    else
      Memory->MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
    std::vector<ExprPtr> Roots{Memory, local(1)};
    // Many roots share most of their graph; the last roots also share an
    // ordered indirect target, which is not an ordinary call argument.
    for (unsigned I = 0; I < 256; ++I)
      Roots.push_back(
          HighExpr::makeBinop(NdOp::INT_ADD, Roots[I], Roots[I + 1]));
    auto Indirect = HighExpr::makeCall("indirect", 0x4000, {local(2)});
    Indirect->IsIndirectCall = true;
    Indirect->IndirectTarget = Memory;
    Roots.push_back(Indirect);
    Roots.push_back(nullptr);
    const auto Ancestors = findOrderedMemoryAncestors(Roots);
    for (const auto &Root : Roots)
      EXPECT_EQ(Ancestors.count(Root.get()) != 0,
                Root && Root->hasOrderedMemoryAccess());
    EXPECT_FALSE(Ancestors.count(Indirect->Operands.front().get()));
  }

  auto A = HighExpr::makeUnary(NdOp::INT_NEGATE, local(0));
  auto B = HighExpr::makeUnary(NdOp::INT_NEGATE, A);
  A->Operands[0] = B;
  EXPECT_TRUE(findOrderedMemoryAncestors({A, B}).empty());
  auto Memory = HighExpr::makeLoad(local(1), NdType::makeInt(8),
                                   NdMemoryOrdering::Acquire);
  A->Operands.push_back(Memory);
  const auto Ancestors = findOrderedMemoryAncestors({B});
  EXPECT_EQ(Ancestors.size(), 3U);
  EXPECT_TRUE(Ancestors.count(A.get()));
  EXPECT_TRUE(Ancestors.count(B.get()));
  EXPECT_TRUE(Ancestors.count(Memory.get()));
  A->Operands.clear(); // Break the deliberately malformed cycle.
}

TEST(HighControlFlowSemantics, MemoryBoundaryLeavesRetainTheirAncestors) {
  for (const auto &Leaf : {local(0), HighExpr::makeConst(7, 8),
                           HighExpr::makeCall("callee", 0x4000, {})}) {
    const auto Clean = local(1);
    const auto Shared = HighExpr::makeBinop(NdOp::INT_ADD, Leaf, Clean);
    auto Call = HighExpr::makeCall("indirect", 0x5000, {Clean});
    Call->IsIndirectCall = true;
    Call->IndirectTarget = Shared;
    const auto Outer = HighExpr::makeUnary(NdOp::INT_NEGATE, Call);
    std::vector<ExprPtr> Roots{Outer, Shared, Leaf, Clean, nullptr};
    EXPECT_TRUE(findOrderedMemoryAncestors(Roots).empty());
    for (const bool NonDefaultSpace : {false, true}) {
      if (NonDefaultSpace)
        Leaf->MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
      else
        Leaf->MemoryOrdering = NdMemoryOrdering::Acquire;
      const auto LeafOnly =
          findOrderedMemoryAncestors({Leaf, Clean, Leaf, nullptr});
      EXPECT_EQ(LeafOnly.size(), 1U);
      EXPECT_TRUE(LeafOnly.contains(Leaf.get()));
      const auto Ancestors = findOrderedMemoryAncestors(Roots);
      EXPECT_EQ(Ancestors.size(), 4U);
      for (const auto &Expected : {Leaf, Shared, Call, Outer})
        EXPECT_TRUE(Ancestors.contains(Expected.get()));
      EXPECT_FALSE(Ancestors.contains(Clean.get()));
      Leaf->MemoryOrdering = NdMemoryOrdering::None;
      Leaf->MemoryAddressSpace = NdMemoryAddressSpace::Default;
      std::reverse(Roots.begin(), Roots.end());
      EXPECT_TRUE(findOrderedMemoryAncestors(Roots).empty());
    }
  }
}

TEST(HighControlFlowSemantics, BackEdgeSeesTheLaterOrderedOperand) {
  auto Observed = HighExpr::makeLoad(local(0), NdType::makeInt(8),
                                     NdMemoryOrdering::Acquire);
  auto Parent = HighExpr::makeBinop(NdOp::INT_ADD, local(1), Observed);
  auto Compare =
      HighExpr::makeBinop(NdOp::INT_LESS, Parent, HighExpr::makeConst(0, 8));
  // The comparison closes a cycle before traversal reaches the load.
  Parent->Operands[0] = Compare;
  HighFunc F;
  F.Body = {result(0, Parent), result(1, Compare)};
  EXPECT_FALSE(simplifyAllExprs(F.Body));
  EXPECT_EQ(Parent->Operands[0], Compare);
  EXPECT_EQ(F.Body.back().RetVal, Compare);
  Parent->Operands.clear();
}

TEST(HighControlFlowSemantics, IndirectTargetsConstrainOnlyTheirAncestors) {
  for (const bool Nested : {false, true}) {
    auto Leaf = local(0);
    Leaf->SourceObservedLoad = true;
    auto Target = Nested ? HighExpr::makeUnary(NdOp::INT_NEGATE, Leaf) : Leaf;
    auto Indirect = HighExpr::makeCall("indirect", 0x5000, {});
    Indirect->IsIndirectCall = true;
    Indirect->IndirectTarget = Target;
    auto Compare = [](const ExprPtr &E) {
      return HighExpr::makeBinop(NdOp::INT_LESS, E, HighExpr::makeConst(0, 8));
    };
    auto Ordered = Compare(Indirect);
    auto Pure = Compare(local(1));
    HighFunc F;
    F.Body = {result(0, Pure), result(1, Ordered), result(2, Pure),
              result(3, Ordered)};
    EXPECT_TRUE(simplifyAllExprs(F.Body));
    EXPECT_EQ(F.Body[0].RetVal->Kind, ExprKind::Const);
    EXPECT_EQ(F.Body[2].RetVal, F.Body[0].RetVal);
    EXPECT_EQ(F.Body[1].RetVal, Ordered);
    EXPECT_EQ(F.Body[3].RetVal, Ordered);
    EXPECT_EQ(Indirect->IndirectTarget, Target);
    EXPECT_FALSE(simplifyAllExprs(F.Body));
  }
}

TEST(HighControlFlowSemantics, SharedOrderedComparisonsRemainObservable) {
  for (const bool Reverse : {false, true}) {
    HighFunc F;
    auto Memory = HighExpr::makeLoad(local(0), NdType::makeInt(8),
                                     NdMemoryOrdering::Acquire);
    auto Identity =
        HighExpr::makeBinop(NdOp::INT_ADD, Memory, HighExpr::makeConst(0, 8));
    auto Shared = Identity;
    for (unsigned I = 0; I < 512; ++I) {
      Shared = HighExpr::makeBinop(NdOp::INT_ADD, Shared, local(1));
      auto Compare = HighExpr::makeBinop(NdOp::INT_LESS, Shared,
                                         HighExpr::makeConst(0, 8));
      F.Body.push_back(result(0, Compare));
    }
    if (Reverse)
      std::reverse(F.Body.begin(), F.Body.end());
    simplifyAllExprs(F.Body);
    for (const auto &Statement : F.Body) {
      EXPECT_EQ(Statement.RetVal->Op, NdOp::INT_LESS);
      EXPECT_TRUE(Statement.RetVal->hasOrderedMemoryAccess());
    }
    const auto &First = Reverse ? F.Body.back() : F.Body.front();
    ASSERT_EQ(First.RetVal->Operands.size(), 2u);
    auto Sum = First.RetVal->Operands.front();
    ASSERT_EQ(Sum->Operands.size(), 2u);
    EXPECT_EQ(Sum->Operands.front(), Identity);
    // Each pass recomputes ordering. An ordinary load allows x + 0 to
    // simplify to x, but evaluating x is still required even for x <u 0.
    Memory->MemoryOrdering = NdMemoryOrdering::None;
    EXPECT_TRUE(simplifyAllExprs(F.Body));
    EXPECT_EQ(Sum->Operands.front(), Memory);
    for (const auto &Statement : F.Body) {
      EXPECT_EQ(Statement.RetVal->Op, NdOp::INT_LESS);
      EXPECT_FALSE(Statement.RetVal->hasOrderedMemoryAccess());
    }
    // Only the all-local tree permits dropping the entire operand.
    Sum->Operands.front() = local(0);
    EXPECT_TRUE(simplifyAllExprs(F.Body));
    for (const auto &Statement : F.Body) {
      EXPECT_EQ(Statement.RetVal->Kind, ExprKind::Const);
      EXPECT_EQ(Statement.RetVal->ConstVal, 0U);
    }
  }
}

TEST(HighControlFlowSemantics, LowSlicesIgnoreOnlyUnobservedConcatPadding) {
  for (unsigned LowBytes : {1U, 2U, 4U}) {
    for (unsigned HighBytes : {1U, 2U, 4U}) {
      auto High = byteSlice(local(0), 0, HighBytes);
      auto Low = byteSlice(local(0), HighBytes, LowBytes);
      auto Joined = concatenate(High, Low);
      HighFunc Function;
      Function.Body = {result(0, byteSlice(Joined, 0, LowBytes))};
      const auto Before = Function;
      simplifyAllExprs(Function.Body);
      EXPECT_EQ(Function.Body[0].RetVal, Low);
      for (unsigned Bit = 0; Bit != 64; ++Bit) {
        const auto Input = uint64_t{1} << Bit;
        EXPECT_EQ(execute(Function, Input), execute(Before, Input));
        EXPECT_EQ(execute(Function, ~Input), execute(Before, ~Input));
      }
    }
  }
  for (const bool Cast : {false, true}) {
    auto Unknown = std::make_shared<HighExpr>();
    Unknown->Kind = ExprKind::Undef;
    Unknown->Type = NdType::makeInt(4, false);
    auto Low = byteSlice(local(0), 0, 4);
    auto Joined = concatenate(Unknown, Low);
    auto View = byteSlice(Joined, 0, 4);
    if (Cast) {
      View->Kind = ExprKind::Cast;
      View->CastTo = View->Type;
      View->Operands = {Joined};
    }
    HighFunc Function;
    Function.Body = {result(0, View), result(0, Joined)};
    simplifyAllExprs(Function.Body);
    EXPECT_EQ(Function.Body[0].RetVal, Low);
    EXPECT_EQ(Function.Body[1].RetVal, Joined);
    EXPECT_EQ(Joined->Operands[0], Unknown);
  }
}

TEST(HighControlFlowSemantics, TruncatedWideArithmeticDropsUnreadUpperHalves) {
  // An x86-64 `int` parameter read through its 64-bit register has undefined
  // upper bytes: `(u32)(concat(?, a) OP concat(?, b))`.  The low bytes of a
  // sum, difference, product or bitwise result read only the operands' low
  // bytes, so the undefined halves drop out and OP runs at 32 bits.
  auto HasUndef = [](const ExprPtr &Root) {
    std::vector<const HighExpr *> Pending{Root.get()};
    while (!Pending.empty()) {
      const HighExpr *E = Pending.back();
      Pending.pop_back();
      if (!E)
        continue;
      if (E->Kind == ExprKind::Undef)
        return true;
      for (const ExprPtr &Operand : E->Operands)
        Pending.push_back(Operand.get());
    }
    return false;
  };
  const std::vector<uint64_t> Inputs = {0, UINT64_MAX,
                                        UINT64_C(0x8765432101234567),
                                        UINT64_C(0x00000001ffffffff)};
  for (NdOp Op : {NdOp::INT_ADD, NdOp::INT_SUB, NdOp::INT_MULT, NdOp::INT_AND,
                  NdOp::INT_OR, NdOp::INT_XOR})
    for (const bool Cast : {false, true}) {
      SCOPED_TRACE(Cast);
      auto A = byteSlice(local(0), 0, 4);
      auto B = byteSlice(local(0), 4, 4);
      auto Wide =
          HighExpr::makeBinop(Op, concatenate(HighExpr::makeUndef(4), A),
                              concatenate(HighExpr::makeUndef(4), B));
      Wide->Type = NdType::makeInt(8, false);
      ExprPtr View = byteSlice(Wide, 0, 4);
      if (Cast) {
        View->Kind = ExprKind::Cast;
        View->CastTo = View->Type;
        View->Operands = {Wide};
      }
      HighFunc F;
      F.Body = {result(0, View)};
      simplifyAllExprs(F.Body);
      const ExprPtr &Narrow = F.Body[0].RetVal;
      ASSERT_EQ(Narrow->Kind, ExprKind::BinOp);
      EXPECT_EQ(Narrow->Op, Op);
      EXPECT_EQ(Narrow->Type->Size, 4u);
      EXPECT_FALSE(HasUndef(Narrow));
      if (Op == NdOp::INT_OR || Op == NdOp::INT_XOR)
        continue;
      for (uint64_t Input : Inputs) {
        const uint64_t Lo = Input & 0xffffffff, Hi = Input >> 32;
        const uint64_t Expected = Op == NdOp::INT_ADD    ? Lo + Hi
                                  : Op == NdOp::INT_SUB  ? Lo - Hi
                                  : Op == NdOp::INT_MULT ? Lo * Hi
                                                         : Lo & Hi;
        EXPECT_EQ(*execute(F, Input) & 0xffffffff, Expected & 0xffffffff);
      }
    }

  // `(hi << 32) | lo` read at 32 bits is `lo`.
  auto Lo = byteSlice(local(0), 0, 4);
  auto Hi = HighExpr::makeUnary(NdOp::INT_ZEXT, byteSlice(local(0), 4, 4));
  Hi->Type = NdType::makeInt(8, false);
  auto Shifted =
      HighExpr::makeBinop(NdOp::INT_LEFT, Hi, HighExpr::makeConst(32, 8));
  Shifted->Type = NdType::makeInt(8, false);
  auto Extended = HighExpr::makeUnary(NdOp::INT_ZEXT, Lo);
  Extended->Type = NdType::makeInt(8, false);
  auto Pair = HighExpr::makeBinop(NdOp::INT_OR, Shifted, Extended);
  Pair->Type = NdType::makeInt(8, false);
  HighFunc F;
  F.Body = {result(0, byteSlice(Pair, 0, 4))};
  simplifyAllExprs(F.Body);
  EXPECT_EQ(F.Body[0].RetVal, Lo);

  // All eight bytes are read: the undefined upper half stays observable.
  auto Full = concatenate(HighExpr::makeUndef(4), byteSlice(local(0), 0, 4));
  HighFunc Observed;
  Observed.Body = {result(0, Full)};
  simplifyAllExprs(Observed.Body);
  EXPECT_TRUE(HasUndef(Observed.Body[0].RetVal));
}

TEST(HighControlFlowSemantics, LowRegisterChoiceCarriesOnlyTheSelectedSlice) {
  // A fault writes a full error register, but its handler reads Wn. Keep
  // SELECT at the transfer boundary so availability follows the chosen
  // payload. A shared parent can still read the original whole register.
  for (bool Cast : {false, true}) {
    auto Old = local(1);
    Old->Type = NdType::makeInt(8, false);
    auto Word = HighExpr::makeBinop(
        NdOp::SELECT, local(0),
        HighExpr::makeConst(uint64_t(-14), 8,
                            ConstantAddressProvenance::Scalar));
    Word->Operands.push_back(Old);
    Word->Type = Old->Type;
    auto Low = byteSlice(Word, 0, 4);
    if (Cast) {
      Low->Kind = ExprKind::Cast;
      Low->CastTo = Low->Type;
      Low->Operands = {Word};
    }
    HighFunc F;
    F.Body = {assign(0, 1, UINT64_C(0x123456789abcdef0)), result(4, Low)};
    simplifyAllExprs(F.Body);
    const auto &Choice = F.Body.back().RetVal;
    ASSERT_EQ(Choice->Op, NdOp::SELECT);
    ASSERT_EQ(Choice->Operands.size(), 3u);
    EXPECT_EQ(Choice->Type->Size, 4);
    EXPECT_EQ(Choice->Operands[1]->Type->Size, 4);
    EXPECT_EQ(Choice->Operands[2]->Type->Size, 4);
    EXPECT_EQ(Word->Operands[2]->Type->Size, 8);
    EXPECT_EQ(execute(F, 0), UINT32_C(0x9abcdef0));
    EXPECT_EQ(execute(F, 1), uint32_t(-14));
  }
}

TEST(HighControlFlowSemantics, AnUnknownByteSliceTravelsAsAnUnknownValue) {
  for (bool Bound : {false, true}) {
    auto Word = HighExpr::makeUndef(8);
    if (Bound) {
      Word->Var = MedVar::makeUnspecified(8, Arch::X64);
      Word->Var.SSAVer = 1;
      Word->Var.AddressOwnerVA = 0x1010;
      Word->Var.StackOff = 0x20;
    }
    auto Slice =
        HighExpr::makeBinop(NdOp::SUBBYTES, Word, HighExpr::makeConst(1, 4));
    Slice->Type = NdType::makeInt(7, false);
    HighFunc F;
    F.Body = {result(0x1020, Slice)};
    simplifyAllExprs(F.Body);
    const auto &Value = F.Body.front().RetVal;
    EXPECT_EQ(Value->Kind, Bound ? ExprKind::BinOp : ExprKind::Undef);
    EXPECT_EQ(Value->Type->Size, 7u);
    if (Bound) {
      ASSERT_FALSE(Value->Operands.empty());
      EXPECT_EQ(Value->Operands[0]->Var.AddressOwnerVA, 0x1010u);
    }
  }
}

TEST(HighControlFlowSemantics, RejectedInliningIsNotProgressButCanBecomeSafe) {
  HighFunc F;
  HighStmt Copy = assign(0x1004, 1, 0);
  Copy.Val =
      HighExpr::makeBinop(NdOp::INT_MULT, local(0), HighExpr::makeConst(0, 8));
  F.Body = {assign(0x1000, 0, 4), Copy, assign(0x1008, 0, 9),
            result(0x100c, local(1))};
  const VarKey Key = varKey(Copy.Dst->Var);
  VarKeyMap<ExprPtr> Candidates{{Key, Copy.Val}};
  const auto Use = F.Body.back().RetVal;
  EXPECT_FALSE(inlineSingleDefs(F.Body, Candidates));
  EXPECT_EQ(F.Body.back().RetVal, Use);
  EXPECT_EQ(execute(F, 0), 0u);

  // The first candidate reads a mutable name. Simplification removes that
  // dependency, so cleanup must allow the next round to prove the new one.
  ASSERT_TRUE(simplifyAllExprs(F.Body));
  Candidates[Key] = F.Body[1].Val;
  ASSERT_TRUE(inlineSingleDefs(F.Body, Candidates));
  ASSERT_EQ(F.Body.back().RetVal->Kind, ExprKind::Const);
  EXPECT_EQ(F.Body.back().RetVal->ConstVal, 0u);
  EXPECT_EQ(execute(F, 0), 0u);
  EXPECT_FALSE(inlineSingleDefs(F.Body, Candidates));
  EXPECT_FALSE(simplifyAllExprs(F.Body));
}

TEST(HighControlFlowSemantics, SimplifierReportsSharedInPlaceOperatorChanges) {
  auto Shared = HighExpr::makeBinop(NdOp::INT_ADD, local(0),
                                    HighExpr::makeConst(uint64_t{0} - 3, 8));
  HighStmt Copy = assign(0x1000, 1, 0);
  Copy.Val = Shared;
  HighFunc F;
  F.Body = {Copy, result(0x1004,
                         HighExpr::makeBinop(NdOp::INT_ADD, Shared, local(1)))};
  ASSERT_TRUE(simplifyAllExprs(F.Body));
  EXPECT_EQ(F.Body[0].Val, Shared);
  EXPECT_EQ(F.Body[1].RetVal->Operands[0], Shared);
  EXPECT_EQ(Shared->Op, NdOp::INT_SUB);
  EXPECT_EQ(Shared->Operands[1]->ConstVal, 3u);
  for (uint64_t Input : {0u, 3u, 100u})
    EXPECT_EQ(execute(F, Input), (Input - 3) * 2);
  EXPECT_FALSE(simplifyAllExprs(F.Body));
}

TEST(HighControlFlowSemantics, SimplifierReportsChildReplacementAtStableRoot) {
  const auto Input = local(0);
  auto Child =
      HighExpr::makeBinop(NdOp::INT_SUB, Input, HighExpr::makeConst(0, 8));
  auto Root =
      HighExpr::makeBinop(NdOp::INT_ADD, Child, HighExpr::makeConst(0x55, 8));
  HighFunc F;
  F.Body = {result(0x1000, Root)};
  ASSERT_TRUE(simplifyAllExprs(F.Body));
  EXPECT_EQ(F.Body[0].RetVal, Root);
  EXPECT_EQ(Root->Operands[0], Input);
  EXPECT_EQ(execute(F, 0x1234), 0x1289u);
  EXPECT_FALSE(simplifyAllExprs(F.Body));
}

TEST(HighControlFlowSemantics, SimplifierReportsInPlaceOperandChanges) {
  auto Difference =
      HighExpr::makeBinop(NdOp::INT_SUB, local(0), HighExpr::makeConst(7, 8));
  auto Root = HighExpr::makeBinop(NdOp::INT_EQUAL, Difference,
                                  HighExpr::makeConst(0, 8));
  HighFunc F;
  F.Body = {result(0x1000, Root)};
  ASSERT_TRUE(simplifyAllExprs(F.Body));
  EXPECT_EQ(F.Body[0].RetVal, Root);
  EXPECT_EQ(Root->Op, NdOp::INT_EQUAL);
  EXPECT_EQ(Root->Operands[0]->Kind, ExprKind::Var);
  EXPECT_EQ(Root->Operands[1]->ConstVal, 7u);
  EXPECT_EQ(execute(F, 7), 1u);
  EXPECT_EQ(execute(F, 8), 0u);
  EXPECT_FALSE(simplifyAllExprs(F.Body));
}

TEST(HighControlFlowSemantics, SimplifierKeepsRelocatableSumOperands) {
  for (const auto Op : {NdOp::INT_EQUAL, NdOp::INT_NOTEQUAL}) {
    for (bool OnRight : {true, false}) {
      auto Address = HighExpr::makeConst(
          0x2040, 8, ConstantAddressProvenance::DataAddress);
      auto Offset =
          HighExpr::makeConst(20, 8, ConstantAddressProvenance::Scalar);
      const auto Sum = HighExpr::makeBinop(NdOp::INT_ADD, local(0),
                                           OnRight ? Offset : Address);
      const auto Comparison =
          HighExpr::makeBinop(Op, Sum, OnRight ? Address : Offset);
      HighFunc F;
      F.Body = {result(0x1000, Comparison)};
      simplifyAllExprs(F.Body);
      ASSERT_EQ(F.Body[0].RetVal, Comparison);
      ASSERT_EQ(Comparison->Operands[0], Sum);
      EXPECT_EQ(Comparison->Operands[1], OnRight ? Address : Offset);
      EXPECT_EQ(Sum->Operands[1], OnRight ? Offset : Address);
    }
  }
}

TEST(HighControlFlowSemantics, SimplifierComparesASumByItsOtherTerm) {
  // Compilers test for -1 as `x + 1 == 0`.  The sum wraps at its width, so
  // its equality with a constant is its other term's with the difference,
  // at every input.  The sum another comparison shares stays, and an
  // ordered comparison, which the wrap would change, is not folded.
  auto Sum =
      HighExpr::makeBinop(NdOp::INT_ADD, local(0), HighExpr::makeConst(1, 8));
  auto Equal =
      HighExpr::makeBinop(NdOp::INT_EQUAL, Sum, HighExpr::makeConst(0, 8));
  auto Ordered =
      HighExpr::makeBinop(NdOp::INT_LESS, Sum, HighExpr::makeConst(5, 8));
  auto NotEqual = HighExpr::makeBinop(
      NdOp::INT_NOTEQUAL,
      HighExpr::makeBinop(NdOp::INT_ADD, HighExpr::makeConst(3, 8), local(0)),
      HighExpr::makeConst(2, 8));
  // Each comparison weighs in by a distinct factor: 4, 2 and 1.
  const auto Weighed = [](ExprPtr Comparison, uint64_t Weight) {
    return HighExpr::makeBinop(NdOp::INT_MULT, std::move(Comparison),
                               HighExpr::makeConst(Weight, 8));
  };
  HighFunc F;
  F.Body = {result(
      0x1000,
      HighExpr::makeBinop(
          NdOp::INT_ADD, Weighed(Equal, 4),
          HighExpr::makeBinop(NdOp::INT_ADD, Weighed(Ordered, 2), NotEqual)))};
  const uint64_t Inputs[] = {0,
                             1,
                             5,
                             0x7FFFFFFFFFFFFFFFull,
                             0x8000000000000000ull,
                             ~uint64_t(0),
                             ~uint64_t(0) - 1};
  std::vector<std::optional<uint64_t>> Before;
  for (const uint64_t Input : Inputs)
    Before.push_back(execute(F, Input));
  ASSERT_TRUE(simplifyAllExprs(F.Body));
  EXPECT_EQ(Equal->Operands[0]->Kind, ExprKind::Var);
  EXPECT_EQ(Equal->Operands[1]->ConstVal, ~uint64_t(0));
  EXPECT_EQ(NotEqual->Operands[0]->Kind, ExprKind::Var);
  EXPECT_EQ(NotEqual->Operands[1]->ConstVal, ~uint64_t(0));
  EXPECT_EQ(Ordered->Operands[0], Sum);
  EXPECT_EQ(Sum->Op, NdOp::INT_ADD);
  for (size_t I = 0; I < std::size(Inputs); ++I)
    EXPECT_EQ(execute(F, Inputs[I]), Before[I]) << Inputs[I];
  EXPECT_FALSE(simplifyAllExprs(F.Body));
}

TEST(HighControlFlowSemantics,
     RefusedOrderedMemorySimplificationIsNotProgress) {
  auto Load = HighExpr::makeLoad(local(0), NdType::makeInt(8));
  Load->MemoryOrdering = NdMemoryOrdering::Acquire;
  auto Root =
      HighExpr::makeBinop(NdOp::INT_MULT, Load, HighExpr::makeConst(0, 8));
  HighFunc F;
  F.Body = {result(0x1000, Root)};
  EXPECT_FALSE(simplifyAllExprs(F.Body));
  EXPECT_EQ(F.Body[0].RetVal, Root);
  EXPECT_EQ(Root->Operands[0], Load);
}

TEST(HighControlFlowSemantics, VectorCarrierSlicesKeepOnlyProvenLowBytes) {
  for (unsigned LowBytes : {4U, 8U})
    for (unsigned Mutation = 0; Mutation < 9; ++Mutation)
      for (const bool Cast : {false, true}) {
        auto High = HighExpr::makeUndef(16 - LowBytes);
        auto Low = HighExpr::makeCall("low_effect", 0x4000, {});
        Low->Type = NdType::makeInt(LowBytes, Mutation == 8);
        if (Mutation == 1)
          High = HighExpr::makeLoad(local(0), NdType::makeInt(16 - LowBytes));
        if (Mutation == 2) {
          High = HighExpr::makeCall("high_effect", 0x5000, {});
          High->Type = NdType::makeInt(16 - LowBytes);
        }
        if (Mutation == 3)
          High->MemoryOrdering = NdMemoryOrdering::Acquire;
        if (Mutation == 4)
          High->IntrinsicOutputs = {local(2)->Var};
        auto Joined = concatenate(High, Low);
        if (Mutation == 5)
          Joined->Type = NdType::makeInt(15, false);
        auto View = byteSlice(Joined, 0, Mutation == 6 ? 16 : LowBytes);
        if (Cast) {
          View->Kind = ExprKind::Cast;
          View->CastTo = View->Type;
          View->Operands = {Joined};
        }
        if (Mutation == 7) {
          if (Cast)
            View->CastTo = NdType::makeFloat(LowBytes);
          else
            View->Operands[1]->ConstVal = 1;
        }
        HighFunc F;
        F.Body = {result(0, View), result(0, Joined)};
        simplifyAllExprs(F.Body);
        if (!Mutation)
          EXPECT_EQ(F.Body[0].RetVal, Low);
        else if (Mutation == 8) {
          ASSERT_EQ(F.Body[0].RetVal->Kind, ExprKind::Cast);
          EXPECT_EQ(F.Body[0].RetVal->Operands[0], Low);
          EXPECT_EQ(F.Body[0].RetVal->CastTo->Size, LowBytes);
          EXPECT_FALSE(F.Body[0].RetVal->CastTo->IsSigned);
        } else
          EXPECT_NE(F.Body[0].RetVal, Low) << Mutation;
        EXPECT_EQ(F.Body[1].RetVal, Joined);
        EXPECT_EQ(Joined->Operands[0], High);
        EXPECT_EQ(Joined->Operands[1], Low);
      }
}

TEST(HighControlFlowSemantics, LowSliceFoldingKeepsEffectsAndObservedUnknowns) {
  for (unsigned Case = 0; Case < 7; ++Case) {
    auto High = byteSlice(local(0), 4, 4);
    auto Low = byteSlice(local(0), 0, 4);
    if (Case == 0 || Case == 1) {
      High = HighExpr::makeLoad(local(1), NdType::makeInt(4, false));
      if (Case == 1)
        High->MemoryOrdering = NdMemoryOrdering::Acquire;
    }
    if (Case == 2) {
      High = HighExpr::makeCall("effect", 0x4000, {});
      High->Type = NdType::makeInt(4, false);
    }
    if (Case == 3) {
      High =
          HighExpr::makeBinop(NdOp::INT_DIV, High, HighExpr::makeConst(0, 4));
      High->Type = NdType::makeInt(4, false);
    }
    auto Joined = concatenate(High, Low);
    auto View = byteSlice(Joined, Case == 4 ? 1 : 0, Case == 5 ? 8 : 4);
    if (Case == 6)
      Joined->Type = NdType::makeInt(4, false);
    HighFunc Function;
    Function.Body = {result(0, View)};
    simplifyAllExprs(Function.Body);
    EXPECT_NE(Function.Body[0].RetVal, Low) << Case;
  }
}

TEST(HighControlFlowSemantics, MaskedLowBitsDiscardOnlyUnobservedConcatHigh) {
  for (unsigned ViewCase = 0; ViewCase != 3; ++ViewCase) {
    auto Low = byteSlice(local(0), 0, 1);
    auto Joined = concatenate(HighExpr::makeUndef(7), Low);
    ExprPtr Value = Joined;
    const unsigned ResultBytes = ViewCase ? 4 : 8;
    if (ViewCase == 1) {
      auto Cast = std::make_shared<HighExpr>();
      Cast->Kind = ExprKind::Cast;
      Cast->Type = Cast->CastTo = NdType::makeInt(ResultBytes, false);
      Cast->Operands = {Joined};
      Value = std::move(Cast);
    } else if (ViewCase == 2)
      Value = byteSlice(Joined, 0, ResultBytes);
    auto Masked = HighExpr::makeBinop(
        NdOp::INT_AND, Value,
        HighExpr::makeConst(1, ViewCase == 1 ? 8 : ResultBytes));
    Masked->Type = NdType::makeInt(ResultBytes, false);
    HighFunc Function;
    Function.Body = {result(0, Masked)};

    simplifyAllExprs(Function.Body);

    ASSERT_EQ(Function.Body[0].RetVal, Masked);
    ASSERT_EQ(Masked->Operands[0]->Kind, ExprKind::UnaryOp);
    EXPECT_EQ(Masked->Operands[0]->Op, NdOp::INT_ZEXT);
    EXPECT_EQ(Masked->Operands[0]->Type->Size, ResultBytes);
    EXPECT_EQ(Masked->Operands[0]->Operands[0], Low);
    for (uint64_t Input :
         {uint64_t{0}, uint64_t{1}, uint64_t{2}, uint64_t{0xff}, UINT64_MAX})
      EXPECT_EQ(execute(Function, Input), Input & 1);
  }
}

TEST(HighControlFlowSemantics, NarrowBitTestDiscardsShiftedUnknownHigh) {
  for (unsigned ViewCase = 0; ViewCase != 2; ++ViewCase) {
    auto Low = byteSlice(local(0), 0, 1);
    auto Joined = concatenate(HighExpr::makeUndef(ViewCase ? 7 : 3), Low);
    ExprPtr Value = ViewCase ? byteSlice(Joined, 0, 4) : Joined;
    auto Shifted =
        HighExpr::makeBinop(NdOp::INT_RIGHT, Value, HighExpr::makeConst(0, 4));
    Shifted->Type = NdType::makeInt(4, false);
    auto Masked =
        HighExpr::makeBinop(NdOp::INT_AND, Shifted, HighExpr::makeConst(1, 4));
    Masked->Type = NdType::makeInt(ViewCase ? 4 : 1, false);
    HighFunc Function;
    Function.Body = {result(0, Masked)};

    simplifyAllExprs(Function.Body);

    ASSERT_EQ(Function.Body[0].RetVal, Masked);
    EXPECT_NE(Masked->Operands[0], Shifted) << ViewCase;
    for (uint64_t Input :
         {uint64_t{0}, uint64_t{1}, uint64_t{2}, uint64_t{0xff}, UINT64_MAX})
      EXPECT_EQ(execute(Function, Input), Input & 1) << ViewCase;
  }
}

TEST(HighControlFlowSemantics, ShiftedMaskKeepsObservedOrEffectfulHigh) {
  for (unsigned Case = 0; Case != 3; ++Case) {
    ExprPtr High = HighExpr::makeUndef(3);
    if (Case == 1) {
      High = HighExpr::makeCall("effect", 0x4000, {});
      High->Type = NdType::makeInt(3, false);
    }
    auto Joined = concatenate(High, byteSlice(local(0), 0, 1));
    auto Shifted = HighExpr::makeBinop(
        NdOp::INT_RIGHT, Joined, HighExpr::makeConst(Case == 2 ? 1 : 0, 4));
    Shifted->Type = NdType::makeInt(4, false);
    auto Masked = HighExpr::makeBinop(
        NdOp::INT_AND, Shifted, HighExpr::makeConst(Case == 0 ? 0x100 : 1, 4));
    Masked->Type = NdType::makeInt(4, false);
    HighFunc Function;
    Function.Body = {result(0, Masked)};

    simplifyAllExprs(Function.Body);

    // A shift by zero is its operand; the high part stays either way.
    EXPECT_EQ(Masked->Operands[0], Case == 2 ? Shifted : Joined) << Case;
  }
}

TEST(HighControlFlowSemantics, MaskedConcatKeepsObservedOrEffectfulHigh) {
  for (unsigned Case = 0; Case != 3; ++Case) {
    ExprPtr High = HighExpr::makeUndef(7);
    if (Case == 1) {
      High = HighExpr::makeCall("effect", 0x4000, {});
      High->Type = NdType::makeInt(7, false);
    }
    auto Joined = concatenate(High, byteSlice(local(0), 0, 1));
    auto Masked = HighExpr::makeBinop(
        NdOp::INT_AND, Joined, HighExpr::makeConst(Case == 0 ? 0x100 : 1, 8));
    Masked->Type = NdType::makeInt(8, false);
    if (Case == 2)
      Joined->Type = NdType::makeInt(7, false);
    HighFunc Function;
    Function.Body = {result(0, Masked)};

    simplifyAllExprs(Function.Body);

    EXPECT_EQ(Masked->Operands[0], Joined) << Case;
  }
}

TEST(HighControlFlowSemantics, ReconstructedEqualityKeepsOnlyFeasibleUses) {
  auto F = relationalPhiCopy(true, true);
  F.Body[2].Cond->Operands[1] =
      concatenate(byteSlice(local(0), 4, 4), byteSlice(local(0), 0, 4));
  EXPECT_FALSE(eliminateHighDeadPhiCopies(F));
  simplifyAllExprs(F.Body);
  ASSERT_TRUE(eliminateHighDeadPhiCopies(F));
  for (uint64_t Value : {uint64_t{0}, uint64_t{7}, UINT64_MAX})
    EXPECT_EQ(execute(F, Value), Value == 7 ? 42u : 7u);
}

TEST(HighControlFlowSemantics, RetainedCopyKeepsDependenciesInEveryContext) {
  auto F = guardedPhiCopy();
  auto Copy = assign(0, 3, 0);
  Copy.Val = local(1);
  Copy.IsPhiCopy = true;
  F.Body.insert(F.Body.begin() + 1, Copy);
  F.Body[2].Body[0].RetVal = local(3);
  // Although the false path never uses local 3, its source assignment remains
  // because the true path does. Its RHS must remain valid in both contexts.
  EXPECT_FALSE(eliminateHighDeadPhiCopies(F));
  EXPECT_THROW(execute(F, 0), std::runtime_error);
  EXPECT_EQ(execute(F, 1), 42u);
}

TEST(HighControlFlowSemantics, PhiAnnotationCannotDiscardObservableLoads) {
  auto F = guardedPhiCopy();
  auto &Copy = F.Body[0].ElseBody[0];
  Copy.Val =
      HighExpr::makeLoad(HighExpr::makeConst(0x4000, 8), NdType::makeInt(8));
  EXPECT_FALSE(eliminateHighDeadPhiCopies(F));
  EXPECT_EQ(F.Body[0].ElseBody[0].Val->Kind, ExprKind::Load);
  Copy.Val = HighExpr::makeCall("side_effect", 0x5000, {});
  EXPECT_FALSE(eliminateHighDeadPhiCopies(F));
}

TEST(HighControlFlowSemantics, ConditionalDefaultKeepsItsExclusivePath) {
  for (bool PhiCopies : {false, true})
    for (uint64_t Lookup : {uint64_t{0}, uint64_t{9}}) {
      HighFunc F;
      auto Null = assign(0x1028, 3, 0);
      Null.IsPhiCopy = PhiCopies;
      auto Entry = conditional(0x1000, Null.Addr);
      Entry.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(0),
                                       HighExpr::makeConst(0, 8));
      auto Existing = conditional(0x1014, 0x102c);
      Existing.Cond =
          HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(PhiCopies ? 1 : 3),
                              HighExpr::makeConst(0, 8));
      auto Copy = assign(0x1014, 3, 0);
      Copy.Val = local(1);
      Copy.IsPhiCopy = true;
      if (PhiCopies)
        Existing.Body.insert(Existing.Body.begin(), Copy);
      F.Body = {Entry, assign(0x1010, PhiCopies ? 1 : 3, Lookup), Existing,
                assign(0x1020, PhiCopies ? 2 : 3, 19)};
      if (PhiCopies) {
        auto Created = Copy;
        Created.Addr = 0x1024;
        Created.Val = local(2);
        F.Body.push_back(Created);
      }
      F.Body.push_back(jump(0x1024, 0x102c));
      F.Body.push_back(Null);
      F.Body.push_back(result(0x102c, local(3)));
      ASSERT_EQ(execute(F, 0), 0u);
      ASSERT_EQ(execute(F, 1), Lookup ? 9u : 19u);
      structureIfElse(F, 10);
      EXPECT_EQ(execute(F, 0), 0u);
      EXPECT_EQ(execute(F, 1), Lookup ? 9u : 19u);
    }
}

TEST(HighControlFlowSemantics, SharedMergeDoesNotHideAnotherFalseArmEntry) {
  HighFunc F;
  auto Enter = conditional(0x1004, 0x1020);
  Enter.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(0, 8));
  auto Skip = conditional(0x1010, 0x1040);
  Skip.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(1, 8));
  auto Increment = assign(0x1020, 1, 0);
  Increment.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
  F.Body = {
      assign(0x1000, 1, 5),    Enter, Skip, Increment, jump(0x1030, 0x1040),
      result(0x1040, local(1))};
  for (uint64_t Input : {uint64_t{0}, uint64_t{1}, uint64_t{2}})
    ASSERT_EQ(execute(F, Input), Input == 1 ? 5u : 6u);
  structureIfElse(F, 10);
  for (uint64_t Input : {uint64_t{0}, uint64_t{1}, uint64_t{2}})
    EXPECT_EQ(execute(F, Input), Input == 1 ? 5u : 6u);
}

TEST(HighControlFlowSemantics, NestedDiamondKeepsOuterSinglePredecessorEntry) {
  HighFunc F;
  F.Entry = 0x1000;
  auto Outer = conditional(0x1000, 0x1040);
  Outer.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(0, 8));
  auto Inner = conditional(0x1010, 0x1050);
  Inner.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(1, 8));
  F.Body = {Outer,
            Inner,
            assign(0x1020, 1, 2),
            jump(0x1030, 0x1060),
            assign(0x1040, 1, 1),
            jump(0x1044, 0x1060),
            assign(0x1050, 1, 0),
            result(0x1060, local(1))};

  MedFunc Med;
  Med.Entry = F.Entry;
  const va_t Starts[] = {0x1000, 0x1010, 0x1020, 0x1040, 0x1050, 0x1060};
  const va_t Ends[] = {0x1000, 0x1010, 0x1030, 0x1044, 0x1050, 0x1060};
  Med.Blocks.resize(6);
  for (int I = 0; I < 6; ++I) {
    auto &Block = Med.Blocks[I];
    Block.Id = I;
    Block.StartAddr = Starts[I];
    MedOp Last;
    Last.Addr = Ends[I];
    Last.Opcode = I < 2 ? NdOp::COND_BR : I == 5 ? NdOp::RETURN : NdOp::BRANCH;
    Block.Ops = {Last};
  }
  Med.Blocks[0].Succs = {1, 3};
  Med.Blocks[1].Preds = {0};
  Med.Blocks[1].Succs = {2, 4};
  Med.Blocks[2].Preds = {1};
  Med.Blocks[2].Succs = {5};
  Med.Blocks[3].Preds = {0};
  Med.Blocks[3].Succs = {5};
  Med.Blocks[4].Preds = {1};
  Med.Blocks[4].Succs = {5};
  Med.Blocks[5].Preds = {2, 3, 4};

  for (uint64_t Input : {uint64_t{0}, uint64_t{1}, uint64_t{2}})
    ASSERT_EQ(execute(F, Input), Input == 0 ? 1u : Input == 1 ? 0u : 2u);
  structureIfElse(F, 10, &Med);
  for (uint64_t Input : {uint64_t{0}, uint64_t{1}, uint64_t{2}})
    EXPECT_EQ(execute(F, Input), Input == 0 ? 1u : Input == 1 ? 0u : 2u);
}

TEST(HighControlFlowSemantics, AProgramsOwnErrCallEndsNoBlock) {
  // A program may define err for itself (gawk does): a call to it ends its
  // block only where its own proof says the call never returns, as a call
  // to exit ends one by its name alone.
  const auto Statement = [](const char *Callee, bool Proven) {
    HighStmt S;
    S.Kind = StmtKind::Call;
    S.CallExpr = HighExpr::makeCall(Callee, 0x2000, {});
    S.CallExpr->DoesNotReturn = Proven;
    return S;
  };
  EXPECT_FALSE(highStmtEndsItsBlock(Statement("err", false)));
  EXPECT_TRUE(highStmtEndsItsBlock(Statement("err", true)));
  EXPECT_TRUE(highStmtEndsItsBlock(Statement("exit", false)));
}

TEST(HighControlFlowSemantics, ABlockAfterAThrowKeepsItsJoinValue) {
  // `if (x) { throw; L: v = 0; } else { v = 1; } return v;`: a catch resumes
  // at L, a block of its own after the throw.  The rule that takes what
  // follows a throw for dead moved the arms' common `v =` past the if, and
  // the copy it kept was the other arm's, so L returned 1.
  HighFunc F;
  F.Entry = 0x1000;
  HighStmt Branch;
  Branch.Kind = StmtKind::IfElse;
  Branch.Addr = 0x1000;
  Branch.Cond = local(0);
  HighStmt Throw;
  Throw.Kind = StmtKind::Call;
  Throw.Addr = 0x1010;
  Throw.CallExpr = HighExpr::makeCall("_CxxThrowException", 0x5000, {});
  Branch.Body = {Throw, assign(0x1020, 1, 0)};
  Branch.ElseBody = {assign(0x1030, 1, 1)};
  F.Body = {Branch, result(0x1040, local(1))};

  MedFunc Med;
  Med.Entry = F.Entry;
  const va_t Starts[] = {0x1000, 0x1010, 0x1020, 0x1030, 0x1040};
  const NdOp Last[] = {NdOp::COND_BR, NdOp::CALL, NdOp::BRANCH, NdOp::BRANCH,
                       NdOp::RETURN};
  Med.Blocks.resize(5);
  for (int I = 0; I < 5; ++I) {
    Med.Blocks[I].Id = I;
    Med.Blocks[I].StartAddr = Starts[I];
    MedOp Op;
    Op.Addr = Starts[I];
    Op.Opcode = Last[I];
    Med.Blocks[I].Ops = {Op};
  }
  Med.Blocks[0].Succs = {1, 3};
  Med.Blocks[1].Preds = {0};
  Med.Blocks[2].Succs = {4};
  Med.Blocks[3].Preds = {0};
  Med.Blocks[3].Succs = {4};
  Med.Blocks[4].Preds = {2, 3};

  structureIfElse(F, 10, &Med);
  bool Zero = false;
  walkStmts(F.Body, [&](const HighStmt &S) {
    Zero |= S.Kind == StmtKind::Assign && S.Val &&
            S.Val->Kind == ExprKind::Const && S.Val->ConstVal == 0;
  });
  EXPECT_TRUE(Zero) << "the continuation's own `v = 0` was dropped";
}

TEST(HighControlFlowSemantics, AnImpliedTestAJumpEntersKeepsItsLabel) {
  // A CIL field store after a conditional value, each null test of the
  // object raising its exception and a checked operation in each arm:
  //   if (o == 0) throw; if (!d) goto other;
  //   if (o == 0) throw; if (e) throw; v = 2; goto join;
  //   other: if (o == 0) throw; if (f) throw; v = 3; goto join;
  //   join: if (o == 0) throw; *o = v; return;
  // The last test of o holds wherever the first one did, but jumps enter it:
  // dropping it as implied would leave them without its label.
  const auto Null = [] {
    return HighExpr::makeBinop(NdOp::INT_EQUAL, local(0),
                               HighExpr::makeConst(0, 8));
  };
  const auto Test = [&](va_t Address, ExprPtr Cond, va_t Target) {
    HighStmt S = conditional(Address, Target);
    S.Cond = std::move(Cond);
    return S;
  };
  const auto Raise = [](va_t Address) {
    HighStmt S;
    S.Kind = StmtKind::Call;
    S.Addr = Address;
    S.CallExpr = HighExpr::makeCall("raise", 0x5000, {});
    S.CallExpr->Type = NdType::makeVoid();
    S.CallExpr->DoesNotReturn = true;
    return S;
  };
  HighStmt Store;
  Store.Kind = StmtKind::Store;
  Store.Addr = 0x1604;
  Store.StoreAddr = local(0);
  Store.StoreVal = local(2);
  HighStmt Return;
  Return.Kind = StmtKind::Return;
  Return.Addr = 0x1608;
  HighFunc F;
  F.Body = {Test(0x1000, Null(), 0x1700),
            Test(0x1004, HighExpr::makeUnary(NdOp::BOOL_NOT, local(3)), 0x1400),
            Test(0x1008, Null(), 0x1710),
            Test(0x100C, local(4), 0x1720),
            assign(0x1010, 2, 2),
            jump(0x1014, 0x1600),
            Test(0x1400, Null(), 0x1730),
            Test(0x1404, local(5), 0x1740),
            assign(0x1408, 2, 3),
            jump(0x140C, 0x1600),
            Test(0x1600, Null(), 0x1750),
            Store,
            Return,
            Raise(0x1700),
            Raise(0x1710),
            Raise(0x1720),
            Raise(0x1730),
            Raise(0x1740),
            Raise(0x1750)};
  structureIfElse(F, 10);
  std::set<va_t> Starts, Targets;
  walkStmts(F.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Goto)
      Targets.insert(S.GotoTarget);
    else if (S.Addr && S.Addr != InvalidVA)
      Starts.insert(S.Addr);
  });
  std::string Text;
  for (const auto &S : F.Body)
    Text += S.str() + "\n";
  for (va_t Target : Targets)
    EXPECT_TRUE(Starts.count(Target))
        << "a jump to 0x" << std::hex << Target << " lost its label\n"
        << Text;
}

TEST(HighControlFlowSemantics, TargetReturnIsNotAnEarlyFallthroughReturn) {
  HighFunc F;
  auto Nested = conditional(0x1004, 0x1040);
  Nested.Kind = StmtKind::IfElse;
  Nested.ElseBody = {jump(0x1008, 0x1040)};
  F.Body = {conditional(0x1000, 0x1020), Nested,
            result(0x1028, HighExpr::makeConst(7, 8)),
            result(0x1040, HighExpr::makeConst(9, 8))};
  ASSERT_EQ(execute(F, 0), 9u);
  ASSERT_EQ(execute(F, 1), 7u);
  structureIfElse(F, 1);
  EXPECT_EQ(execute(F, 0), 9u);
  EXPECT_EQ(execute(F, 1), 7u);
}

TEST(HighControlFlowSemantics, SharedReturnRemainsOnItsFallthroughPath) {
  HighFunc F;
  F.Body = {assign(0x1000, 1, 3), conditional(0x1004, 0x1040),
            assign(0x1008, 1, 11), result(0x1040, local(1))};
  ASSERT_EQ(execute(F, 0), 11u);
  ASSERT_EQ(execute(F, 1), 3u);
  structureIfElse(F, 10);
  EXPECT_EQ(execute(F, 0), 11u);
  EXPECT_EQ(execute(F, 1), 3u);
}

TEST(HighControlFlowSemantics, ExclusiveReturnCanStillBeInlined) {
  HighFunc F;
  F.Body = {conditional(0x1000, 0x1020), jump(0x1004, 0x1040),
            result(0x1028, HighExpr::makeConst(7, 8)),
            result(0x1040, HighExpr::makeConst(9, 8))};
  structureIfElse(F, 10);
  EXPECT_EQ(execute(F, 0), 9u);
  EXPECT_EQ(execute(F, 1), 7u);
  ASSERT_EQ(F.Body.front().Kind, StmtKind::If);
  ASSERT_FALSE(F.Body.front().Body.empty());
  EXPECT_EQ(F.Body.front().Body.back().Kind, StmtKind::Return);
}

size_t statementCount(const HighFunc &F) {
  size_t Count = 0;
  walkStmts(F.Body, [&](const HighStmt &) { ++Count; });
  return Count;
}

HighStmt nestedValue(va_t Address) {
  auto Tail = assign(0, 2, 17);
  for (unsigned Depth = 0; Depth < 8; ++Depth) {
    HighStmt Branch;
    Branch.Kind = StmtKind::IfElse;
    Branch.Cond = HighExpr::makeConst(1, 1);
    Branch.Body.push_back(std::move(Tail));
    Branch.ElseBody = {assign(0, 2, 19)};
    Tail = std::move(Branch);
  }
  Tail.Addr = Address;
  return Tail;
}

TEST(HighControlFlowSemantics, SharedNestedTailKeepsPhiEdgesWithoutGrowth) {
  for (bool WithMed : {false, true}) {
    HighFunc F;
    auto Branch = conditional(0x1004, 0x1040);
    auto Phi = assign(0x1004, 1, 7);
    Phi.IsPhiCopy = true;
    Branch.Body.insert(Branch.Body.begin(), Phi);
    F.Body = {
        assign(0x1000, 1, 3), Branch, assign(0x1008, 1, 11),
        nestedValue(0x1040),
        result(0x1080, HighExpr::makeBinop(NdOp::INT_ADD, local(1), local(2)))};
    MedFunc Med;
    Med.Blocks.resize(1);
    Med.Blocks.front().StartAddr = 0x1040;
    Med.Blocks.front().Preds = {0};
    const size_t Before = statementCount(F);
    ASSERT_EQ(execute(F, 0), 28u);
    ASSERT_EQ(execute(F, 1), 24u);
    structureIfElse(F, 10, WithMed ? &Med : nullptr);
    EXPECT_EQ(execute(F, 0), 28u);
    EXPECT_EQ(execute(F, 1), 24u);
    EXPECT_LE(statementCount(F), Before);
  }
}

TEST(HighControlFlowSemantics, DeepStableContainersPreserveEveryReturnPath) {
  // Stable trees must not require an exponential number of child traversals.
  // The independent interpreter checks both entered and bypassed paths; the
  // generous time limit distinguishes duplicate recursion from runner noise.
  for (auto Kind :
       {StmtKind::Block, StmtKind::While, StmtKind::Switch, StmtKind::SEHTry}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    HighStmt Leaf = result(0x2000, local(0));
    for (unsigned Depth = 0; Depth < 48; ++Depth) {
      HighStmt Parent;
      Parent.Kind = Kind;
      Parent.Addr = 0x1000 + 4 * Depth;
      if (Kind == StmtKind::While)
        Parent.Cond = local(0);
      if (Kind == StmtKind::Switch) {
        Parent.SwitchExpr = local(0);
        Parent.Cases.push_back({1, {std::move(Leaf)}});
        Parent.DefaultBody = {
            result(0x3000 + 4 * Depth, HighExpr::makeConst(19, 8))};
      } else {
        Parent.Body.push_back(std::move(Leaf));
      }
      Leaf = std::move(Parent);
    }
    HighFunc F;
    F.Body = {Leaf, result(0x4000, HighExpr::makeConst(99, 8))};
    std::vector<std::optional<uint64_t>> Before;
    for (uint64_t Input : {0u, 1u, 2u, 255u})
      Before.push_back(execute(F, Input));
    const auto Started = std::chrono::steady_clock::now();
    structureIfElse(F, 10);
    EXPECT_LT(std::chrono::steady_clock::now() - Started,
              std::chrono::seconds(5));
    size_t Index = 0;
    for (uint64_t Input : {0u, 1u, 2u, 255u})
      EXPECT_EQ(execute(F, Input), Before[Index++]);
  }
}

TEST(HighControlFlowSemantics, ImpliedTestsWithElseArmsDoNotRevisitTheirTree) {
  // `if (x) { if (x) A else B }`: the outer test proves the inner one, whose
  // else arm keeps it a test.  Reporting that as a change sent every list
  // above back over its children: each level of such nesting multiplied the
  // work by four, and a method of fourteen levels took minutes.
  HighStmt Leaf = result(0x9000, HighExpr::makeConst(7, 8));
  for (unsigned Depth = 0; Depth < 14; ++Depth) {
    HighStmt Inner;
    Inner.Kind = StmtKind::IfElse;
    Inner.Addr = 0x2000 + 8 * Depth;
    Inner.Cond = local(0);
    Inner.Body.push_back(std::move(Leaf));
    Inner.ElseBody.push_back(
        result(0x3000 + 8 * Depth, HighExpr::makeConst(100 + Depth, 8)));
    HighStmt Outer;
    Outer.Kind = StmtKind::If;
    Outer.Addr = 0x1000 + 8 * Depth;
    Outer.Cond = local(0);
    Outer.Body.push_back(std::move(Inner));
    Leaf = std::move(Outer);
  }
  HighFunc F;
  F.Body = {Leaf, result(0x8000, HighExpr::makeConst(99, 8))};
  std::vector<std::optional<uint64_t>> Before;
  for (uint64_t Input : {0u, 1u})
    Before.push_back(execute(F, Input));
  ASSERT_EQ(Before[0], 99u);
  ASSERT_EQ(Before[1], 7u);
  const auto Started = std::chrono::steady_clock::now();
  structureIfElse(F, 10);
  EXPECT_LT(std::chrono::steady_clock::now() - Started,
            std::chrono::seconds(5));
  size_t Index = 0;
  for (uint64_t Input : {0u, 1u})
    EXPECT_EQ(execute(F, Input), Before[Index++]);
}

TEST(HighControlFlowSemantics, ExternalElseTailIsNotCloned) {
  HighFunc F;
  F.Body = {conditional(0x1000, 0x1080), jump(0x1004, 0x1040),
            nestedValue(0x1040), result(0x1048, local(2)),
            result(0x1080, HighExpr::makeConst(7, 8))};
  const size_t Before = statementCount(F);
  ASSERT_EQ(execute(F, 0), 17u);
  ASSERT_EQ(execute(F, 1), 7u);
  structureIfElse(F, 10);
  EXPECT_EQ(execute(F, 0), 17u);
  EXPECT_EQ(execute(F, 1), 7u);
  EXPECT_LE(statementCount(F), Before);
}

TEST(HighControlFlowSemantics, BackwardTargetDoesNotConsumeItsOwnConditional) {
  HighFunc F;
  auto Increment = assign(0x1004, 1, 0);
  Increment.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
  auto Branch = conditional(0x1008, 0x1004);
  Branch.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(1), local(0));
  F.Body = {assign(0x1000, 1, 0), Increment, Branch, result(0x1010, local(1))};
  const size_t Before = statementCount(F);
  for (unsigned Count = 1; Count <= 8; ++Count)
    ASSERT_EQ(execute(F, Count), Count);
  structureIfElse(F, 10);
  for (unsigned Count = 1; Count <= 8; ++Count)
    EXPECT_EQ(execute(F, Count), Count);
  EXPECT_LE(statementCount(F), Before);
}

TEST(HighControlFlowSemantics, SwitchEntryIntoTargetInteriorRemainsVisible) {
  for (bool DefaultEntry : {false, true}) {
    HighFunc F;
    HighStmt Dispatch;
    Dispatch.Kind = StmtKind::Switch;
    Dispatch.Addr = 0x1000;
    Dispatch.SwitchExpr = local(0);
    Dispatch.Cases.push_back(
        {0, {jump(0x1000, DefaultEntry ? 0x1010 : 0x1084)}});
    Dispatch.DefaultBody = {jump(0x1000, DefaultEntry ? 0x1084 : 0x1010)};
    F.Body = {Dispatch,
              conditional(0x1010, 0x1080),
              jump(0x1014, 0x10a0),
              assign(0x1080, 1, 7),
              result(0x1084, HighExpr::makeConst(9, 8)),
              result(0x10a0, HighExpr::makeConst(11, 8))};
    const auto Zero = execute(F, 0), One = execute(F, 1);
    ASSERT_EQ(Zero, DefaultEntry ? 11u : 9u);
    ASSERT_EQ(One, 9u);
    const size_t Before = statementCount(F);
    structureIfElse(F, 10);
    EXPECT_EQ(execute(F, 0), Zero);
    EXPECT_EQ(execute(F, 1), One);
    EXPECT_LE(statementCount(F), Before);
  }
}

TEST(HighControlFlowSemantics, OverlappingTargetRunRetainsItsSingleOwner) {
  HighFunc F;
  F.Body = {conditional(0x1000, 0x1004), jump(0x1004, 0x1020),
            result(0x1020, HighExpr::makeConst(7, 8))};
  const size_t Before = statementCount(F);
  ASSERT_EQ(execute(F, 0), 7u);
  ASSERT_EQ(execute(F, 1), 7u);
  structureIfElse(F, 10);
  EXPECT_EQ(execute(F, 0), 7u);
  EXPECT_EQ(execute(F, 1), 7u);
  EXPECT_LE(statementCount(F), Before);
}

TEST(HighControlFlowSemantics, MovedBranchKeepsItsNonadjacentSuccessor) {
  for (bool ExplicitGoto : {false, true}) {
    HighFunc F;
    F.Body = {conditional(0x1000, 0x1080), assign(0x1004, 1, 3),
              jump(0x1008, 0x1100), result(0x1040, HighExpr::makeConst(91, 8)),
              assign(0x1080, 1, 7)};
    if (ExplicitGoto)
      F.Body.push_back(jump(0x1084, 0x1100));
    F.Body.push_back(result(0x1100, local(1)));
    const size_t Before = statementCount(F);
    ASSERT_EQ(execute(F, 0), 3u);
    ASSERT_EQ(execute(F, 1), 7u);
    structureIfElse(F, 10);
    EXPECT_EQ(execute(F, 0), 3u);
    EXPECT_EQ(execute(F, 1), 7u);
    EXPECT_LE(statementCount(F), Before);
  }
}

TEST(HighControlFlowSemantics, ImmediateTargetKeepsBothEdgesAndPhiCopies) {
  for (bool WithPhi : {false, true}) {
    HighFunc F;
    auto Branch = conditional(0x1004, 0x1008);
    if (WithPhi) {
      auto Phi = assign(0x1004, 1, 7);
      Phi.IsPhiCopy = true;
      Branch.Body.insert(Branch.Body.begin(), Phi);
    }
    F.Body = {assign(0x1000, 1, 3), Branch, result(0x1008, local(1))};
    ASSERT_EQ(execute(F, 0), 3u);
    ASSERT_EQ(execute(F, 1), WithPhi ? 7u : 3u);
    structureIfElse(F, 10);
    EXPECT_EQ(execute(F, 0), 3u);
    EXPECT_EQ(execute(F, 1), WithPhi ? 7u : 3u);
  }
}

TEST(HighControlFlowSemantics, DistantJoinReadKeepsTakenPhiCopy) {
  HighFunc F;
  auto Branch = conditional(0x1004, 0x1040);
  auto Copy = assign(0x1004, 1, 0);
  Copy.Val = local(2);
  Copy.IsPhiCopy = true;
  Branch.Body.insert(Branch.Body.begin(), Copy);
  HighStmt Work;
  Work.Kind = StmtKind::If;
  Work.Addr = 0x1008;
  Work.Cond = HighExpr::makeConst(1, 1);
  Work.Body = {assign(0x100c, 3, 5)};
  F.Body = {assign(0x1000, 1, 3), assign(0x1002, 2, 7), Branch, Work};
  for (int I = 0; I < 12; ++I)
    F.Body.push_back(assign(0x1040 + I * 4, 100 + I, I));
  F.Body.push_back(result(0x1080, local(1)));

  ASSERT_EQ(execute(F, 0), 3u);
  ASSERT_EQ(execute(F, 1), 7u);
  structureIfElse(F, 1);
  EXPECT_EQ(execute(F, 0), 3u);
  EXPECT_EQ(execute(F, 1), 7u);
  structureIfElse(F, 10);
  EXPECT_EQ(execute(F, 0), 3u);
  EXPECT_EQ(execute(F, 1), 7u);
}

TEST(HighControlFlowSemantics, ExceptionalTargetKeepsItsExternalEntry) {
  HighFunc F;
  F.Body = {conditional(0x1000, 0x1020), jump(0x1004, 0x1040),
            result(0x1028, HighExpr::makeConst(7, 8)),
            result(0x1040, HighExpr::makeConst(9, 8))};
  MedFunc Med;
  Med.Blocks.resize(3);
  for (int I = 0; I < 3; ++I) {
    Med.Blocks[I].Id = I;
    Med.Blocks[I].StartAddr = 0x1000 + I * 0x20;
  }
  Med.Blocks[0].Succs = {1, 2};
  Med.Blocks[1].Preds = {0};
  Med.Blocks[2].Preds = {0};
  ExceptionalEdge ToHandler;
  ToHandler.BlockId = 1;
  ToHandler.TargetVA = 0x1020;
  ToHandler.Kind = ExceptionalEdgeKind::ItaniumCatchPad;
  Med.Blocks[2].ExceptionalSuccs = {ToHandler};
  ToHandler.BlockId = 2;
  Med.Blocks[1].ExceptionalPreds = {ToHandler};
  auto EnterHandler = [](HighFunc Handler) {
    Handler.Body.insert(Handler.Body.begin(), jump(0, 0x1020));
    return execute(Handler, 0);
  };
  ASSERT_EQ(EnterHandler(F), 7u);
  structureIfElse(F, 10, &Med);
  EXPECT_EQ(execute(F, 0), 9u);
  EXPECT_EQ(execute(F, 1), 7u);
  EXPECT_EQ(EnterHandler(F), 7u);
}

void expectUniqueGotoTargets(const HighFunc &F) {
  std::map<va_t, size_t> Labels;
  walkStmts(F.Body, [&](const HighStmt &S) {
    if (S.Addr && S.Addr != InvalidVA)
      ++Labels[S.Addr];
  });
  walkStmts(F.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Goto)
      EXPECT_EQ(Labels[S.GotoTarget], 1u) << "target " << S.GotoTarget;
  });
}

std::pair<HighFunc, MedFunc> branchWithInternalLoop() {
  HighFunc F;
  auto Increment = assign(0x1054, 1, 0);
  Increment.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
  HighStmt Break;
  Break.Kind = StmtKind::Break;
  Break.Addr = 0x1058;
  HighStmt Exit;
  Exit.Kind = StmtKind::If;
  Exit.Addr = 0x1058;
  Exit.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(1), HighExpr::makeConst(3, 8));
  Exit.Body = {Break};
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Addr = Loop.LoopHeaderAddr = 0x1050;
  Loop.Cond = HighExpr::makeConst(1, 1);
  Loop.Body = {Increment, Exit};
  F.Body = {
      conditional(0x1000, 0x1040), jump(0x1004, 0x1080),
      assign(0x1044, 1, 0),        Loop,
      result(0x1060, local(1)),    result(0x1080, HighExpr::makeConst(7, 8))};

  MedFunc Med;
  Med.Blocks.resize(5);
  const va_t Starts[] = {0x1000, 0x1040, 0x1050, 0x1060, 0x1080};
  const va_t Ends[] = {0x1000, 0x1044, 0x1058, 0x1060, 0x1080};
  for (int I = 0; I < 5; ++I) {
    auto &Block = Med.Blocks[I];
    Block.Id = I;
    Block.StartAddr = Starts[I];
    Block.EndAddr = Ends[I] + 4;
    MedOp Last;
    Last.Addr = Ends[I];
    Last.Opcode = I == 0 || I == 2 ? NdOp::COND_BR
                  : I == 1         ? NdOp::BRANCH
                                   : NdOp::RETURN;
    Block.Ops = {Last};
  }
  Med.Blocks[0].Succs = {1, 4};
  Med.Blocks[1].Preds = {0};
  Med.Blocks[1].Succs = {2};
  Med.Blocks[2].Preds = {1, 2};
  Med.Blocks[2].Succs = {2, 3};
  Med.Blocks[3].Preds = {2};
  Med.Blocks[4].Preds = {0};
  return {std::move(F), std::move(Med)};
}

TEST(HighControlFlowSemantics, InternalLoopPredecessorsKeepTheirBranchOwner) {
  auto [F, Med] = branchWithInternalLoop();
  const size_t Before = statementCount(F);
  ASSERT_EQ(execute(F, 0), 7u);
  ASSERT_EQ(execute(F, 1), 3u);
  structureIfElse(F, 10, &Med);
  EXPECT_EQ(execute(F, 0), 7u);
  EXPECT_EQ(execute(F, 1), 3u);
  EXPECT_LE(statementCount(F), Before);
  ASSERT_EQ(F.Body.front().Kind, StmtKind::If);
  EXPECT_TRUE(
      std::any_of(F.Body.front().Body.begin(), F.Body.front().Body.end(),
                  [](const HighStmt &S) { return S.Kind == StmtKind::While; }));
  expectUniqueGotoTargets(F);
}

TEST(HighControlFlowSemantics,
     UnprovenLoopPredecessorsCannotHideTheSharedTail) {
  for (unsigned Mode = 0; Mode < 8; ++Mode) {
    SCOPED_TRACE(Mode);
    auto [F, Med] = branchWithInternalLoop();
    if (Mode == 0) {
      MedBlock External;
      External.Id = 5;
      External.StartAddr = 0x1090;
      External.Succs = {2};
      MedOp Last;
      Last.Opcode = NdOp::BRANCH;
      Last.Addr = 0x1090;
      External.Ops = {Last};
      Med.Blocks.push_back(External);
      Med.Blocks[2].Preds.push_back(5);
    } else if (Mode == 1) {
      Med.Blocks[2].Preds.push_back(-1);
    } else if (Mode == 2) {
      HighStmt External;
      External.Addr = 0x1044;
      F.Body.push_back(External);
    } else if (Mode == 3) {
      Med.Blocks[0].Succs.push_back(2);
      Med.Blocks[2].Preds.push_back(0);
    } else if (Mode == 4) {
      Med.Blocks[1].Ops.clear();
    } else if (Mode == 5) {
      Med.Blocks[1].Id = 99;
    } else if (Mode == 6) {
      Med.Blocks[1].Succs.clear();
    } else {
      Med.Blocks[2].Id = 99;
    }
    const size_t Before = statementCount(F);
    structureIfElse(F, 10, &Med);
    EXPECT_EQ(execute(F, 0), 7u);
    EXPECT_EQ(execute(F, 1), 3u);
    EXPECT_LE(statementCount(F), Before);
    EXPECT_TRUE(
        std::any_of(F.Body.begin(), F.Body.end(), [](const HighStmt &S) {
          return S.Kind == StmtKind::While && S.Addr == 0x1050;
        }));
    expectUniqueGotoTargets(F);
  }
}

TEST(HighControlFlowSemantics, SharedPhiTailDoesNotRequireAnEliminatedLabel) {
  HighFunc F;
  auto Branch = conditional(0x1004, 0x1040);
  auto Phi = assign(0x1004, 1, 7);
  Phi.IsPhiCopy = true;
  Branch.Body.insert(Branch.Body.begin(), Phi);
  F.Body = {assign(0x1000, 1, 3), Branch, assign(0x1008, 1, 11),
            result(0x1048, HighExpr::makeBinop(NdOp::INT_ADD, local(1),
                                               HighExpr::makeConst(1, 8)))};
  const size_t Before = statementCount(F);
  ASSERT_EQ(execute(F, 0), 12u);
  ASSERT_EQ(execute(F, 1), 8u);
  structureIfElse(F, 10);
  EXPECT_EQ(execute(F, 0), 12u);
  EXPECT_EQ(execute(F, 1), 8u);
  EXPECT_LE(statementCount(F), Before);
  ASSERT_EQ(F.Body.back().Kind, StmtKind::Return);
  EXPECT_EQ(F.Body.back().Addr, 0x1048u);
  expectUniqueGotoTargets(F);
}

HighFunc nestedDiamondWithSharedReturn() {
  auto Outer = conditional(0x1000, 0x1080);
  Outer.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(0, 8));
  HighStmt Inner;
  Inner.Kind = StmtKind::IfElse;
  Inner.Addr = 0x1004;
  Inner.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(1, 8));
  Inner.Body = {assign(0x1040, 1, 1), jump(0x1044, 0x1100)};
  Inner.ElseBody = {assign(0x1060, 1, 2), jump(0x1064, 0x1100)};
  HighFunc F;
  F.Body = {Outer, Inner, assign(0x1080, 1, 0), result(0x1104, local(1))};
  return F;
}

TEST(HighControlFlowSemantics, NestedDiamondKeepsItsSharedReturnVisible) {
  auto F = nestedDiamondWithSharedReturn();
  const size_t Before = statementCount(F);
  for (uint64_t Input : {0, 1, 2, 3})
    ASSERT_EQ(execute(F, Input), Input < 2 ? Input : 2u);
  structureIfElse(F, 10);
  for (uint64_t Input : {0, 1, 2, 3})
    EXPECT_EQ(execute(F, Input), Input < 2 ? Input : 2u);
  EXPECT_LE(statementCount(F), Before);
  expectUniqueGotoTargets(F);
}

TEST(HighControlFlowSemantics, CommonTransferKeepsItsReferencedEntry) {
  for (bool Exceptional : {false, true}) {
    auto F = nestedDiamondWithSharedReturn();
    MedFunc Med;
    if (Exceptional) {
      Med.Blocks.resize(1);
      ExceptionalEdge Entry;
      Entry.TargetVA = 0x1044;
      Med.Blocks[0].ExceptionalPreds = {Entry};
    } else {
      // A switch entry can enter this transfer without executing its arm.
      // Keep it present even though ordinary inputs below never take it.
      HighStmt Dispatch;
      Dispatch.Kind = StmtKind::Switch;
      Dispatch.SwitchExpr = local(0);
      Dispatch.Cases.push_back({99, {jump(0, 0x1044)}});
      F.Body.insert(F.Body.begin(), Dispatch);
    }
    structureIfElse(F, 10, Exceptional ? &Med : nullptr);
    for (uint64_t Input : {0, 1, 2, 3})
      EXPECT_EQ(execute(F, Input), Input < 2 ? Input : 2u);
    size_t EntryCount = 0;
    walkStmts(F.Body, [&](const HighStmt &S) {
      if (S.Kind == StmtKind::Goto && S.Addr == 0x1044 &&
          S.GotoTarget == 0x1100)
        ++EntryCount;
    });
    EXPECT_EQ(EntryCount, 1u);
  }
}

TEST(HighControlFlowSemantics, ExternalFalsePrefixEntryRemainsReachable) {
  HighFunc F;
  HighStmt Dispatch;
  Dispatch.Kind = StmtKind::Switch;
  Dispatch.Addr = 0x1004;
  Dispatch.SwitchExpr = local(0);
  Dispatch.Cases.push_back({0, {jump(0, 0x1020)}});
  Dispatch.DefaultBody = {jump(0, 0x1010)};
  F.Body = {assign(0x1000, 1, 3), Dispatch, conditional(0x1010, 0x1060),
            assign(0x1020, 1, 9), result(0x1068, local(1))};
  ASSERT_EQ(execute(F, 0), 9u);
  ASSERT_EQ(execute(F, 1), 3u);
  structureIfElse(F, 10);
  EXPECT_EQ(execute(F, 0), 9u);
  EXPECT_EQ(execute(F, 1), 3u);
  EXPECT_TRUE(std::any_of(F.Body.begin(), F.Body.end(), [](const HighStmt &S) {
    return S.Kind == StmtKind::Assign && S.Addr == 0x1020;
  }));
}

std::pair<HighFunc, MedFunc> branchWithScalarContinuation(bool SharedHeader) {
  HighStmt Break;
  Break.Kind = StmtKind::Break;
  auto Add = [](va_t Address, int Dst, int Src, uint64_t Increment) {
    auto S = assign(Address, Dst, 0);
    S.Val = HighExpr::makeBinop(NdOp::INT_ADD, local(Src),
                                HighExpr::makeConst(Increment, 8));
    return S;
  };
  HighStmt VectorLoop;
  VectorLoop.Kind = StmtKind::While;
  VectorLoop.Addr = VectorLoop.LoopHeaderAddr = 0x1040;
  VectorLoop.Cond = HighExpr::makeConst(1, 1);
  VectorLoop.Body = {Add(0x1044, 1, 1, 10), Break};
  auto Early = conditional(0x1050, 0x1120);
  Early.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(2, 8));
  Early.Body = {assign(0x1054, 4, 111), jump(0, 0x1120)};
  HighStmt Inner;
  Inner.Kind = StmtKind::IfElse;
  Inner.Addr = 0x1004;
  Inner.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(0),
                                   HighExpr::makeConst(1, 8));
  Inner.Body = {assign(0x1020, 1, 100), VectorLoop, Early, assign(0x1058, 2, 0),
                jump(0, 0x1100)};
  Inner.ElseBody = {assign(0x1008, 1, 10), assign(0x100C, 2, 0),
                    jump(0x1010, 0x1100)};
  Inner.Body[3].IsPhiCopy = true;
  Inner.ElseBody[0].IsPhiCopy = true;
  Inner.ElseBody[1].IsPhiCopy = true;
  HighStmt Outer;
  Outer.Kind = StmtKind::IfElse;
  Outer.Addr = 0x1000;
  Outer.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(0, 8));
  Outer.ElseBody = {Inner};
  HighStmt ScalarLoop;
  ScalarLoop.Kind = StmtKind::While;
  ScalarLoop.Addr = ScalarLoop.LoopHeaderAddr = 0x1100;
  ScalarLoop.Cond = HighExpr::makeConst(1, 1);
  auto Exit = conditional(0x1114, 0);
  Exit.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(2), HighExpr::makeConst(2, 8));
  Exit.Body = {Break};
  ScalarLoop.Body = {Add(SharedHeader ? 0x1100 : 0x1104, 3, 1, 0),
                     Add(SharedHeader ? 0x1100 : 0x1108, 1, 3, 1),
                     Add(0x1110, 2, 2, 1), Exit};
  HighStmt Label;
  Label.Kind = StmtKind::Block;
  Label.Addr = 0x1120;
  HighFunc F;
  F.Body = {Outer,      result(0x1080, HighExpr::makeConst(7, 8)),
            ScalarLoop, Add(0x111C, 4, 1, 0),
            Label,      result(0x1124, local(4))};

  MedFunc Med;
  Med.Blocks.resize(3);
  for (int I = 0; I < 3; ++I)
    Med.Blocks[I].Id = I;
  MedOp Branch;
  Branch.Opcode = NdOp::COND_BR;
  Branch.Addr = 0x1000;
  Med.Blocks[0].StartAddr = 0x0FFC;
  Med.Blocks[0].Ops = {Branch};
  Med.Blocks[0].Succs = {1, 2};
  MedOp Return;
  Return.Opcode = NdOp::RETURN;
  Return.Addr = 0x1080;
  Med.Blocks[1].StartAddr = 0x1070;
  Med.Blocks[1].Ops = {Return};
  Med.Blocks[1].Preds = {0};
  Med.Blocks[2].StartAddr = 0x1004;
  return {std::move(F), std::move(Med)};
}

TEST(HighControlFlowSemantics, NestedContinuationsPreserveBothLoopsAndReturns) {
  for (bool SharedHeader : {false, true}) {
    for (bool ReverseArms : {false, true}) {
      auto [F, Med] = branchWithScalarContinuation(SharedHeader);
      if (ReverseArms) {
        std::swap(F.Body[0].Body, F.Body[0].ElseBody);
        F.Body[0].Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, F.Body[0].Cond);
      }
      const uint64_t Expected[] = {7, 12, 111, 112, 112};
      for (uint64_t Input = 0; Input < 5; ++Input)
        ASSERT_EQ(execute(F, Input), Expected[Input]);
      const size_t Before = statementCount(F);
      foldStructuredContinuations(F, &Med);
      for (uint64_t Input = 0; Input < 5; ++Input)
        EXPECT_EQ(execute(F, Input), Expected[Input]);
      size_t Loops = 0, Gotos = 0, PhiCopies = 0;
      walkStmts(F.Body, [&](const HighStmt &S) {
        Loops += S.Kind == StmtKind::While;
        Gotos += S.Kind == StmtKind::Goto;
        PhiCopies += S.IsPhiCopy;
      });
      EXPECT_EQ(Loops, 2u);
      EXPECT_EQ(Gotos, 0u);
      EXPECT_EQ(PhiCopies, 3u);
      EXPECT_LE(statementCount(F), Before);
      expectUniqueGotoTargets(F);
    }
  }
}

TEST(HighControlFlowSemantics, ContinuationFoldingPreservesExternalEntries) {
  for (va_t Entry : {0x1010, 0x1080, 0x1070}) {
    auto [F, Med] = branchWithScalarContinuation(false);
    HighStmt Dispatch;
    Dispatch.Kind = StmtKind::Switch;
    Dispatch.SwitchExpr = local(0);
    Dispatch.Cases.push_back({99, {jump(0, Entry)}});
    F.Body.insert(F.Body.begin(), Dispatch);
    foldStructuredContinuations(F, &Med);
    EXPECT_EQ(execute(F, 0), 7u);
    EXPECT_EQ(execute(F, 1), 12u);
    EXPECT_EQ(execute(F, 2), 111u);
    size_t Entries = 0;
    walkStmts(F.Body, [&](const HighStmt &S) {
      Entries +=
          S.Addr == Entry && (Entry == 0x1010 ? S.Kind == StmtKind::Goto
                                              : S.Kind == StmtKind::Return);
    });
    if (Entry == 0x1010)
      EXPECT_EQ(Entries, 1u);
    else {
      // The native block entry may already have been erased by DCE.
      EXPECT_TRUE(
          std::any_of(F.Body.begin(), F.Body.end(), [](const HighStmt &S) {
            return S.Kind == StmtKind::Return && S.Addr == 0x1080;
          }));
      EXPECT_EQ(execute(F, 99), 7u);
    }
  }
}

TEST(HighControlFlowSemantics, ContinuationFoldingKeepsDeadReturnEntryLabels) {
  for (bool SharedHeader : {false, true}) {
    for (bool ReverseArms : {false, true}) {
      auto [F, Med] = branchWithScalarContinuation(SharedHeader);
      HighStmt Label;
      Label.Kind = StmtKind::Block;
      Label.Addr = Med.Blocks[1].StartAddr;
      F.Body.insert(F.Body.begin() + 1, Label);
      if (ReverseArms) {
        std::swap(F.Body[0].Body, F.Body[0].ElseBody);
        F.Body[0].Cond = HighExpr::makeUnary(NdOp::BOOL_NOT, F.Body[0].Cond);
      }
      const uint64_t Expected[] = {7, 12, 111, 112, 112};
      for (uint64_t Input = 0; Input < 5; ++Input)
        ASSERT_EQ(execute(F, Input), Expected[Input]);
      foldStructuredContinuations(F, &Med);
      for (uint64_t Input = 0; Input < 5; ++Input)
        EXPECT_EQ(execute(F, Input), Expected[Input]);
      size_t Gotos = 0, Labels = 0;
      walkStmts(F.Body, [&](const HighStmt &S) {
        Gotos += S.Kind == StmtKind::Goto;
        Labels += S.Kind == StmtKind::Block && S.Addr == Label.Addr;
      });
      EXPECT_EQ(Gotos, 0u);
      EXPECT_EQ(Labels, 1u);
      expectUniqueGotoTargets(F);
    }
  }
}

TEST(HighControlFlowSemantics, ReturnEntryLabelsRequireExclusiveNativeOwner) {
  for (unsigned Mutation = 0; Mutation < 7; ++Mutation) {
    auto [F, Med] = branchWithScalarContinuation(false);
    HighStmt Label;
    Label.Kind = StmtKind::Block;
    Label.Addr = Med.Blocks[1].StartAddr;
    if (Mutation == 0)
      F.Entry = Label.Addr;
    else if (Mutation == 1)
      Med.Entry = Label.Addr;
    else if (Mutation == 2)
      Label.Addr = 0x1074; // Not an operation or entry in the return block.
    else if (Mutation == 3)
      Label.Body = {assign(0x1074, 5, 42)};
    else if (Mutation == 4)
      Label.ElseBody = {assign(0x1074, 5, 42)};
    else if (Mutation == 5)
      F.Body.push_back(Label); // A duplicate is not an exclusive label.
    else {
      HighStmt Dispatch;
      Dispatch.Kind = StmtKind::Switch;
      Dispatch.SwitchExpr = local(0);
      Dispatch.Cases.push_back({99, {jump(0, Label.Addr)}});
      F.Body.push_back(Dispatch);
    }
    F.Body.insert(F.Body.begin() + 1, Label);
    foldStructuredContinuations(F, &Med);
    size_t Gotos = 0;
    walkStmts(F.Body, [&](const HighStmt &S) {
      Gotos += S.Kind == StmtKind::Goto && S.GotoTarget == 0x1100;
    });
    EXPECT_EQ(Gotos, 1u) << Mutation;
    EXPECT_EQ(F.Body[1].Addr, Label.Addr) << Mutation;
    EXPECT_EQ(F.Body[2].Kind, StmtKind::Return) << Mutation;
  }
}

TEST(HighControlFlowSemantics, ContinuationFoldingRequiresExactLoopEntry) {
  for (unsigned Mutation = 0; Mutation < 5; ++Mutation) {
    auto [F, Med] = branchWithScalarContinuation(true);
    auto &Loop = F.Body[2];
    if (Mutation == 0)
      Loop.Cond = local(0);
    else if (Mutation == 1)
      Loop.Body.insert(Loop.Body.begin(), assign(0x1104, 5, 42));
    else if (Mutation == 2)
      Loop.Body.push_back(assign(0x1100, 5, 42));
    else if (Mutation == 3)
      F.Body.push_back(assign(0x1100, 5, 42));
    else
      Loop.LoopHeaderAddr = 0x1104;
    foldStructuredContinuations(F, &Med);
    size_t Gotos = 0;
    walkStmts(F.Body, [&](const HighStmt &S) {
      Gotos += S.Kind == StmtKind::Goto && S.GotoTarget == 0x1100;
    });
    EXPECT_EQ(Gotos, 1u) << Mutation;
    EXPECT_EQ(F.Body[1].Kind, StmtKind::Return) << Mutation;
  }
}

TEST(HighControlFlowSemantics, ContinuationFoldingRequiresNativeReturnOwner) {
  for (unsigned Mutation = 0; Mutation < 9; ++Mutation) {
    auto [F, Med] = branchWithScalarContinuation(false);
    if (Mutation == 0)
      Med.Blocks[1].Preds.push_back(2);
    else if (Mutation == 1)
      Med.Blocks[0].Succs = {2};
    else if (Mutation == 2)
      Med.Blocks[0].Id = 2;
    else if (Mutation == 3)
      Med.Blocks[0].Ops.clear();
    else if (Mutation == 4)
      Med.Blocks[0].Ops.back().Addr = 0x1004;
    else if (Mutation == 5)
      Med.Blocks[1].ExceptionalPreds.push_back({});
    else if (Mutation == 6)
      F.Entry = 0x1080;
    else if (Mutation == 7)
      Med.Entry = 0x1070;
    else
      Med.Entry = 0x1080;
    foldStructuredContinuations(F, &Med);
    EXPECT_EQ(F.Body[1].Kind, StmtKind::Return) << Mutation;
    EXPECT_EQ(F.Body[1].Addr, 0x1080u) << Mutation;
    for (uint64_t Input : {0, 1, 2, 3})
      EXPECT_EQ(execute(F, Input), Input == 0   ? 7u
                                   : Input == 1 ? 12u
                                   : Input == 2 ? 111u
                                                : 112u);
  }
  auto [F, Med] = branchWithScalarContinuation(false);
  F.Entry = 0x1080;
  foldStructuredContinuations(F);
  EXPECT_EQ(F.Body[1].Kind, StmtKind::Return);
  EXPECT_EQ(F.Body[1].Addr, 0x1080u);
}

TEST(HighControlFlowSemantics, ReturnContinuationRejectsEffectsAndAmbiguity) {
  for (unsigned Mutation = 0; Mutation < 5; ++Mutation) {
    auto [F, Med] = branchWithScalarContinuation(false);
    if (Mutation == 0)
      F.Body[4].Body = {assign(0x1120, 4, 42)};
    else if (Mutation == 1)
      F.Body.back().RetVal = HighExpr::makeLoad(HighExpr::makeConst(0x8000, 8),
                                                NdType::makeInt(8));
    else if (Mutation == 2)
      F.Body.push_back(assign(0x1120, 4, 42));
    else if (Mutation == 3)
      F.Body.back().RetVal->MemoryOrdering = NdMemoryOrdering::Acquire;
    else
      F.Body.insert(F.Body.begin() + 5, assign(0x1122, 4, 42));
    foldStructuredContinuations(F, &Med);
    size_t Gotos = 0;
    walkStmts(F.Body, [&](const HighStmt &S) {
      Gotos += S.Kind == StmtKind::Goto && S.GotoTarget == 0x1120;
    });
    EXPECT_EQ(Gotos, 1u) << Mutation;
  }
}

MedVar machineValue(int Id, Arch Architecture) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = Id;
  V.Size = 8;
  V.TheArch = Architecture;
  return V;
}
MedOp operation(NdOp Opcode, va_t Address, MedVar Output,
                std::initializer_list<MedVar> Inputs) {
  MedOp O;
  O.Opcode = Opcode;
  O.Addr = Address;
  O.Output = Output;
  for (const auto &Input : Inputs)
    O.addInput(Input);
  return O;
}

TEST(HighControlFlowSemantics, ThreadedSoleSuccessorKeepsItsTransferAndPhi) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64}) {
    MedFunc M;
    M.Entry = 0x1000;
    M.Name = "threaded_single_successor";
    M.ReturnType = NdType::makeInt(8, false);
    auto Input = machineValue(0, Architecture);
    Input.Kind = MedVar::Param;
    Input.RegOff = getTargetRegInfo(Architecture).IntParamRegs[0];
    M.Params = {Input};
    auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
    M.Blocks.resize(4);
    for (int I = 0; I < 4; ++I) {
      M.Blocks[I].Id = I;
      M.Blocks[I].StartAddr = 0x1000 + I * 0x100;
      M.Blocks[I].EndAddr = M.Blocks[I].StartAddr + 0x20;
    }
    M.Blocks[0].Succs = {1, 2, 3};
    M.Blocks[0].Ops = {operation(NdOp::INDIR_BR, 0x1000, {}, {Input})};
    M.SwitchSelectorPlans[{0x1000, 0}] = {};
    M.SwitchSelectorPlans[{0x1000, 0}].Selector = Input;
    M.SwitchSelectorPlans[{0x1000, 0}].ResultSize = 8;
    auto Joined = machineValue(1, Architecture);
    auto Return = machineValue(2, Architecture);
    Return.Kind = MedVar::Reg;
    Return.RegOff = getTargetRegInfo(Architecture).IntReturnReg;
    Return.SSAVer = 1;
    M.Blocks[1].Preds = {0, 2};
    M.Blocks[1].Phis = {{Joined, {{0, C(7)}, {2, C(37)}}}};
    M.Blocks[1].Ops = {operation(NdOp::COPY, 0x1100, Return, {Joined}),
                       operation(NdOp::RETURN, 0x1104, {}, {Return})};
    M.Blocks[2].Preds = {0};
    M.Blocks[2].Succs = {1};
    // Threading an empty jump block leaves the edge in the CFG without a
    // BRANCH operation. Its successor is not the next block in source order.
    M.Blocks[2].Ops = {operation(NdOp::STORE, 0x1200, {}, {C(0x8000), C(19)})};
    M.Blocks[3].Preds = {0};
    auto OtherReturn = Return;
    OtherReturn.SSAVer = 2;
    M.Blocks[3].Ops = {operation(NdOp::COPY, 0x1300, OtherReturn, {C(93)}),
                       operation(NdOp::RETURN, 0x1304, {}, {OtherReturn})};
    JumpTable Table;
    Table.InsnAddr = 0x1000;
    Table.Targets = {0x1100, 0x1200, 0x1300};
    Table.CaseLabels = {0, 1, 2};
    MedToHighConverter Converter;
    M.JumpTables = {Table};
    const auto F = Converter.convert(M, Architecture);
    const uint64_t Expected[] = {7, 37, 93};
    for (uint64_t Condition : {0u, 1u, 2u}) {
      SCOPED_TRACE(Condition);
      EXPECT_NO_THROW(
          EXPECT_EQ(execute(F, Condition, true), Expected[Condition]));
    }
  }
}

TEST(HighControlFlowSemantics, SwitchPublishesTheCaseOfEachTablePosition) {
  // `switch (x) { case 10: case 11: case 12: }` dispatches on `x - 10`. The
  // recovered switch prints 10..12, and the listing labels each table entry
  // with the same case: publish the value that selects every position.
  const Arch Architecture = Arch::X64;
  const auto &TRI = getTargetRegInfo(Architecture);
  MedFunc M;
  M.Entry = 0x1000;
  M.Name = "offset_switch";
  M.ReturnType = NdType::makeInt(8, false);
  auto Input = machineValue(0, Architecture);
  Input.Kind = MedVar::Param;
  Input.RegOff = TRI.IntParamRegs[0];
  M.Params = {Input};
  auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
  const auto Index = machineValue(1, Architecture);
  M.Blocks.resize(4);
  for (int I = 0; I < 4; ++I) {
    M.Blocks[I].Id = I;
    M.Blocks[I].StartAddr = 0x1000 + I * 0x100;
    M.Blocks[I].EndAddr = M.Blocks[I].StartAddr + 0x20;
  }
  M.Blocks[0].Succs = {1, 2, 3};
  M.Blocks[0].Ops = {
      operation(NdOp::INT_ADD, 0x1000, Index, {Input, C(uint64_t(-10))}),
      operation(NdOp::INDIR_BR, 0x1008, {}, {Index})};
  M.SwitchSelectorPlans[{0x1008, 0}] = {};
  M.SwitchSelectorPlans[{0x1008, 0}].Selector = Index;
  M.SwitchSelectorPlans[{0x1008, 0}].ResultSize = 8;
  const uint64_t Results[] = {7, 37, 93};
  for (int I = 1; I < 4; ++I) {
    auto Return = machineValue(2, Architecture);
    Return.Kind = MedVar::Reg;
    Return.RegOff = TRI.IntReturnReg;
    Return.SSAVer = I;
    const va_t Start = M.Blocks[I].StartAddr;
    M.Blocks[I].Preds = {0};
    M.Blocks[I].Ops = {
        operation(NdOp::COPY, Start, Return, {C(Results[I - 1])}),
        operation(NdOp::RETURN, Start + 4, {}, {Return})};
  }
  JumpTable Table;
  Table.InsnAddr = 0x1008;
  Table.Targets = {0x1100, 0x1200, 0x1300};
  Table.CaseLabels = {0, 1, 2};
  MedToHighConverter Converter;
  M.JumpTables = {Table};
  const auto F = Converter.convert(M, Architecture);

  const auto Published = F.SwitchLabelsByJump.find(0x1008);
  ASSERT_NE(Published, F.SwitchLabelsByJump.end());
  EXPECT_EQ(Published->second.Values, (std::vector<uint64_t>{10, 11, 12}));
  EXPECT_EQ(Published->second.DefaultPosition, -1);
  EXPECT_EQ(Published->second.SelectorBits, 64u);
  for (size_t Position = 0; Position < Published->second.Values.size();
       ++Position) {
    SCOPED_TRACE(Position);
    EXPECT_NO_THROW(
        EXPECT_EQ(execute(F, Published->second.Values[Position], true),
                  Results[Position]));
  }
}

TEST(HighControlFlowSemantics, ThreadedFallthroughJumpsPastTheNextBlock) {
  // PiCMCaptureRegistryPropertyInputData: cold code falls into a `jmp` back
  // to the hot path.  Threading that jump-only block leaves a block without a
  // terminator whose sole successor is not the next block; it must not run
  // into the block laid out after it.
  const Arch Architecture = Arch::X64;
  const auto &TRI = getTargetRegInfo(Architecture);
  MedFunc M;
  M.Entry = 0x1000;
  M.Name = "threaded_fallthrough";
  M.ReturnType = NdType::makeInt(8, false);
  auto Input = machineValue(0, Architecture);
  Input.Kind = MedVar::Param;
  Input.RegOff = TRI.IntParamRegs[0];
  M.Params = {Input};
  auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
  auto IsZero = machineValue(1, Architecture);
  IsZero.Size = 1;
  auto Result = [&](int Version) {
    auto V = machineValue(2, Architecture);
    V.Kind = MedVar::Reg;
    V.RegOff = TRI.IntReturnReg;
    V.SSAVer = Version;
    return V;
  };
  M.Blocks.resize(4);
  for (int I = 0; I < 4; ++I) {
    M.Blocks[I].Id = I;
    M.Blocks[I].StartAddr = 0x1000 + I * 0x100;
    M.Blocks[I].EndAddr = M.Blocks[I].StartAddr + 0x20;
  }
  M.Blocks[0].Succs = {2, 1};
  M.Blocks[0].Ops = {operation(NdOp::INT_EQUAL, 0x1000, IsZero, {Input, C(0)}),
                     operation(NdOp::COND_BR, 0x1004, {}, {C(0x1200), IsZero})};
  M.Blocks[1].Preds = {0};
  M.Blocks[1].Succs = {3};
  M.Blocks[1].Ops = {operation(NdOp::COPY, 0x1100, Result(1), {C(5)})};
  M.Blocks[2].Preds = {0};
  M.Blocks[2].Succs = {3};
  M.Blocks[2].Ops = {operation(NdOp::COPY, 0x1200, Result(2), {C(7)})};
  M.Blocks[3].Preds = {1, 2};
  M.Blocks[3].Phis = {{Result(3), {{1, Result(1)}, {2, Result(2)}}}};
  M.Blocks[3].Ops = {operation(NdOp::RETURN, 0x1300, {}, {Result(3)})};
  const auto F = MedToHighConverter().convert(M, Architecture);
  for (uint64_t Condition : {0u, 1u}) {
    SCOPED_TRACE(Condition);
    EXPECT_NO_THROW(
        EXPECT_EQ(execute(F, Condition, true), Condition ? 5u : 7u));
  }
}

namespace {
// A function of blocks at 0x1000 + 0x100 * I that returns its result
// register; the interpreter's input is its first parameter.
MedFunc blockFunction(const char *Name, int Blocks) {
  MedFunc M;
  M.Entry = 0x1000;
  M.Name = Name;
  M.ReturnType = NdType::makeInt(8, false);
  auto Input = machineValue(0, Arch::X64);
  Input.Kind = MedVar::Param;
  Input.RegOff = getTargetRegInfo(Arch::X64).IntParamRegs[0];
  M.Params = {Input};
  M.Blocks.resize(Blocks);
  for (int I = 0; I < Blocks; ++I) {
    M.Blocks[I].Id = I;
    M.Blocks[I].StartAddr = 0x1000 + I * 0x100;
    M.Blocks[I].EndAddr = M.Blocks[I].StartAddr + 0x20;
  }
  return M;
}
MedVar resultValue(int Version) {
  auto V = machineValue(2, Arch::X64);
  V.Kind = MedVar::Reg;
  V.RegOff = getTargetRegInfo(Arch::X64).IntReturnReg;
  V.SSAVer = Version;
  return V;
}
size_t countTests(const HighFunc &F) {
  size_t Tests = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    Tests += S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse;
  });
  return Tests;
}
// The binary operations of \p Opcode the statements of \p F compute, each
// parent of a shared expression counting it once more.
size_t countOperations(HighFunc &F, NdOp Opcode) {
  size_t Count = 0;
  std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (!E)
      return;
    Count += E->Kind == ExprKind::BinOp && E->Op == Opcode;
    E->forEachChildExpr(Visit);
  };
  walkStmts(F.Body, [&](const HighStmt &S) {
    for (const ExprPtr &E : {S.Dst, S.Val, S.Cond, S.RetVal, S.CallExpr})
      Visit(E);
  });
  return Count;
}
} // namespace

TEST(HighControlFlowSemantics, ReusedAddressChoiceKeepsOneDefinition) {
  for (bool Shared : {false, true}) {
    auto M = blockFunction("selected_address", 1);
    for (int I = 1; I <= 2; ++I) {
      auto Parameter = machineValue(I, Arch::X64);
      Parameter.Kind = MedVar::Param;
      Parameter.RegOff = getTargetRegInfo(Arch::X64).IntParamRegs[I];
      M.Params.push_back(Parameter);
    }
    const auto Address = machineValue(3, Arch::X64);
    const auto Member = machineValue(4, Arch::X64);
    const auto Read = machineValue(5, Arch::X64);
    auto Test = machineValue(6, Arch::X64);
    Test.Size = 1;
    auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
    auto &Ops = M.Blocks.front().Ops;
    Ops.push_back(
        operation(NdOp::INT_EQUAL, 0x1000, Test, {M.Params[2], C(0)}));
    Ops.push_back(operation(NdOp::SELECT, 0x1004, Address,
                            {Test, M.Params[1], M.Params[0]}));
    if (Shared) {
      Ops.push_back(operation(NdOp::INT_ADD, 0x1008, Member, {Address, C(8)}));
      Ops.push_back(operation(NdOp::STORE, 0x1008, {}, {Member, C(42)}));
    }
    Ops.push_back(operation(NdOp::LOAD, 0x100c, Read, {Address}));
    Ops.push_back(operation(NdOp::RETURN, 0x1010, {}, {Read}));
    const auto F = MedToHighConverter().convert(M, Arch::X64);
    ASSERT_FALSE(F.Body.empty());
    const auto &First = F.Body.front();
    const bool Captured = First.Kind == StmtKind::Assign && First.Val &&
                          First.Val->Op == NdOp::SELECT;
    EXPECT_EQ(Captured, Shared);
    if (Shared) {
      ASSERT_TRUE(Captured);
      ASSERT_EQ(F.Body.size(), 3u);
      ASSERT_TRUE(F.Body[1].StoreAddr);
      ASSERT_TRUE(F.Body[2].RetVal);
      EXPECT_TRUE(
          F.Body[1].StoreAddr->Operands.at(0)->structuralEq(*First.Dst));
      EXPECT_TRUE(F.Body[2].RetVal->Operands.at(0)->structuralEq(*First.Dst));
    }
  }
}

TEST(HighControlFlowSemantics, JoinCopyReadsASharedValueThroughItsVariable) {
  // `t = x * 3; r = x ? t + 1 : t;` The join PHI takes `t` from one edge
  // and `t + 1`, which only the PHI reads, from the other.  `t` is read
  // twice: it keeps its assignment and both copies read its variable, where
  // inlining it into each would compute the product once per read.
  auto M = blockFunction("shared_join_value", 3);
  const MedVar Input = M.Params[0];
  auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
  const auto Product = machineValue(3, Arch::X64);
  const auto Sum = machineValue(4, Arch::X64);
  auto IsZero = machineValue(1, Arch::X64);
  IsZero.Size = 1;
  M.Blocks[0].Succs = {2, 1};
  M.Blocks[0].Ops = {operation(NdOp::INT_MULT, 0x1000, Product, {Input, C(3)}),
                     operation(NdOp::INT_EQUAL, 0x1004, IsZero, {Input, C(0)}),
                     operation(NdOp::COND_BR, 0x1008, {}, {C(0x1200), IsZero})};
  M.Blocks[1].Preds = {0};
  M.Blocks[1].Succs = {2};
  M.Blocks[1].Ops = {operation(NdOp::INT_ADD, 0x1100, Sum, {Product, C(1)})};
  M.Blocks[2].Preds = {0, 1};
  M.Blocks[2].Phis = {{resultValue(1), {{0, Product}, {1, Sum}}}};
  M.Blocks[2].Ops = {operation(NdOp::RETURN, 0x1200, {}, {resultValue(1)})};
  auto F = MedToHighConverter().convert(M, Arch::X64);
  EXPECT_NO_THROW(EXPECT_EQ(execute(F, 0, true), 0u));
  EXPECT_NO_THROW(EXPECT_EQ(execute(F, 5, true), 16u));
  EXPECT_EQ(countOperations(F, NdOp::INT_MULT), 1u);
  EXPECT_EQ(countOperations(F, NdOp::INT_ADD), 1u);
}

TEST(HighControlFlowSemantics, ConstantBranchKeepsOnlyTheArmThatRuns) {
  // deregister_tm_clones compares two addresses of one object, so its branch
  // always goes one way, and `if (1) { ... } else { ... }` printed both
  // arms. Whichever way a constant branch goes and however its arms are
  // laid out, only the arm that runs remains, without a test.
  auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
  for (uint64_t Condition : {0u, 1u}) {
    for (va_t Target : {va_t{0x1100}, va_t{0x1200}}) {
      for (bool Reverse : {false, true}) {
        SCOPED_TRACE(testing::Message()
                     << Condition << " " << Target << " " << Reverse);
        MedFunc M = blockFunction("constant_branch", 4);
        M.Blocks[0].Succs = {Target == 0x1100 ? 1 : 2,
                             Target == 0x1100 ? 2 : 1};
        if (Reverse)
          std::swap(M.Blocks[0].Succs[0], M.Blocks[0].Succs[1]);
        M.Blocks[0].Ops = {
            operation(NdOp::COND_BR, 0x1004, {},
                      {C(Target), MedVar::makeConst(Condition, 1)})};
        M.Blocks[1].Preds = {0};
        M.Blocks[1].Succs = {3};
        M.Blocks[1].Ops = {
            operation(NdOp::COPY, 0x1100, resultValue(1), {C(5)}),
            operation(NdOp::BRANCH, 0x1104, {}, {C(0x1300)})};
        M.Blocks[2].Preds = {0};
        M.Blocks[2].Succs = {3};
        M.Blocks[2].Ops = {
            operation(NdOp::COPY, 0x1200, resultValue(2), {C(7)})};
        M.Blocks[3].Preds = {1, 2};
        M.Blocks[3].Phis = {
            {resultValue(3), {{1, resultValue(1)}, {2, resultValue(2)}}}};
        M.Blocks[3].Ops = {
            operation(NdOp::RETURN, 0x1300, {}, {resultValue(3)})};
        const auto F = MedToHighConverter().convert(M, Arch::X64);
        EXPECT_EQ(countTests(F), 0u);
        const bool RunsBlock1 = (Target == 0x1100) == (Condition != 0);
        for (uint64_t Input : {0u, 1u})
          EXPECT_NO_THROW(
              EXPECT_EQ(execute(F, Input, true), RunsBlock1 ? 5u : 7u));
      }
    }
  }
}

TEST(HighControlFlowSemantics, AlwaysTakenBranchKeepsAnArmAJumpEnters) {
  // The arm the constant branch never takes is also the target of a later
  // test, so it still runs.
  MedFunc M = blockFunction("entered_arm", 5);
  auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
  auto IsZero = machineValue(1, Arch::X64);
  IsZero.Size = 1;
  M.Blocks[0].Succs = {1, 2};
  M.Blocks[0].Ops = {operation(NdOp::COND_BR, 0x1004, {},
                               {C(0x1100), MedVar::makeConst(1, 1)})};
  M.Blocks[1].Preds = {0};
  M.Blocks[1].Succs = {3};
  M.Blocks[1].Ops = {operation(NdOp::COPY, 0x1100, resultValue(1), {C(5)}),
                     operation(NdOp::BRANCH, 0x1104, {}, {C(0x1300)})};
  M.Blocks[2].Preds = {0, 3};
  M.Blocks[2].Ops = {operation(NdOp::COPY, 0x1200, resultValue(2), {C(7)}),
                     operation(NdOp::RETURN, 0x1204, {}, {resultValue(2)})};
  M.Blocks[3].Preds = {1};
  M.Blocks[3].Succs = {2, 4};
  M.Blocks[3].Ops = {
      operation(NdOp::INT_EQUAL, 0x1300, IsZero, {M.Params.front(), C(0)}),
      operation(NdOp::COND_BR, 0x1304, {}, {C(0x1200), IsZero})};
  M.Blocks[4].Preds = {3};
  M.Blocks[4].Ops = {operation(NdOp::RETURN, 0x1400, {}, {resultValue(1)})};
  const auto F = MedToHighConverter().convert(M, Arch::X64);
  EXPECT_NO_THROW(EXPECT_EQ(execute(F, 0, true), 7u));
  EXPECT_NO_THROW(EXPECT_EQ(execute(F, 1, true), 5u));
}

TEST(HighControlFlowSemantics, AlwaysTakenSkipNeverRunsTheSkippedCall) {
  // A branch that always skips a call: the call never runs. The oracle's
  // `observe` reads memory nothing wrote, so running it throws.
  MedFunc M = blockFunction("always_skipped", 3);
  auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
  M.Blocks[0].Succs = {2, 1};
  M.Blocks[0].Ops = {operation(NdOp::COPY, 0x1000, resultValue(1), {C(7)}),
                     operation(NdOp::COND_BR, 0x1004, {},
                               {C(0x1200), MedVar::makeConst(1, 1)})};
  M.Blocks[1].Preds = {0};
  M.Blocks[1].Succs = {2};
  auto Call = operation(NdOp::CALL, 0x1100, machineValue(3, Arch::X64),
                        {C(0x2000), C(0), C(0x9000)});
  auto Hint = std::make_shared<SourceCallTypeHint>();
  Hint->Signature.ReturnType = M.ReturnType;
  Hint->Signature.Parameters = {{"unused", M.ReturnType, {}},
                                {"address", NdType::makePtr(M.ReturnType), {}}};
  Call.SourceCallHint = Hint;
  M.Blocks[1].Ops = {Call};
  M.Blocks[2].Preds = {0, 1};
  M.Blocks[2].Ops = {operation(NdOp::RETURN, 0x1200, {}, {resultValue(1)})};
  const std::map<va_t, std::string> Names{{0x2000, "observe"}};
  MedToHighConverter Converter;
  Converter.setFuncNames(&Names);
  const auto F = Converter.convert(M, Arch::X64);
  for (uint64_t Input : {0u, 1u}) {
    SCOPED_TRACE(Input);
    EXPECT_NO_THROW(EXPECT_EQ(execute(F, Input, true), 7u));
  }
}

TEST(HighControlFlowSemantics,
     IncomingRegisterBehindAVersionedSeedIsTheParameter) {
  // PiCMCaptureRegistryPropertyInputData: SSA versions a parameter
  // register's entry seed (`COPY RCX.1 = RCX` there, CL being seeded too)
  // while later reads still name the incoming register.  Those reads are the
  // first parameter, not an unknown register.
  const Arch Architecture = Arch::X64;
  const auto &TRI = getTargetRegInfo(Architecture);
  MedFunc M;
  M.Entry = 0x1000;
  M.Name = "versioned_seed";
  M.ReturnType = NdType::makeInt(8, false);
  auto Input = machineValue(0, Architecture);
  Input.Kind = MedVar::Param;
  Input.RegOff = TRI.IntParamRegs[0];
  M.Params = {Input};
  auto Incoming = machineValue(5, Architecture);
  Incoming.Kind = MedVar::Reg;
  Incoming.RegOff = TRI.IntParamRegs[0];
  auto Seeded = Incoming;
  Seeded.SSAVer = 1;
  auto Sum = machineValue(6, Architecture);
  auto Return = machineValue(7, Architecture);
  Return.Kind = MedVar::Reg;
  Return.RegOff = TRI.IntReturnReg;
  Return.SSAVer = 1;
  M.Blocks.resize(1);
  M.Blocks[0].Id = 0;
  M.Blocks[0].StartAddr = 0x1000;
  M.Blocks[0].EndAddr = 0x1020;
  M.Blocks[0].Ops = {operation(NdOp::COPY, 0x1000, Seeded, {Incoming}),
                     operation(NdOp::INT_ADD, 0x1004, Sum,
                               {Incoming, MedVar::makeConst(1, 8)}),
                     operation(NdOp::COPY, 0x1008, Return, {Sum}),
                     operation(NdOp::RETURN, 0x100c, {}, {Return})};
  const auto F = MedToHighConverter().convert(M, Architecture);
  EXPECT_NO_THROW(EXPECT_EQ(execute(F, 41, true), 42u));
}

TEST(HighControlFlowSemantics, GotoToReturnBlockKeepsItsStoreAndLoad) {
  // Both arms jump to `sink = v; r = sink; return r;`.  Folding the jump into
  // `return r` would skip the store and read an undefined value.
  const Arch Architecture = Arch::X64;
  MedFunc M;
  M.Entry = 0x1000;
  M.Name = "store_load_return_tail";
  M.ReturnType = NdType::makeInt(8, false);
  auto Input = machineValue(0, Architecture);
  Input.Kind = MedVar::Param;
  Input.RegOff = getTargetRegInfo(Architecture).IntParamRegs[0];
  M.Params = {Input};
  auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
  M.Blocks.resize(4);
  for (int I = 0; I < 4; ++I) {
    M.Blocks[I].Id = I;
    M.Blocks[I].StartAddr = 0x1000 + I * 0x100;
    M.Blocks[I].EndAddr = M.Blocks[I].StartAddr + 0x20;
  }
  M.Blocks[0].Succs = {1, 2};
  M.Blocks[0].Ops = {operation(NdOp::INDIR_BR, 0x1000, {}, {Input})};
  M.SwitchSelectorPlans[{0x1000, 0}] = {};
  M.SwitchSelectorPlans[{0x1000, 0}].Selector = Input;
  M.SwitchSelectorPlans[{0x1000, 0}].ResultSize = 8;
  for (int I = 1; I < 3; ++I) {
    M.Blocks[I].Preds = {0};
    M.Blocks[I].Succs = {3};
    M.Blocks[I].Ops = {
        operation(NdOp::BRANCH, M.Blocks[I].StartAddr, {}, {C(0x1300)})};
  }
  auto Joined = machineValue(1, Architecture);
  auto Loaded = machineValue(2, Architecture);
  auto Return = machineValue(3, Architecture);
  Return.Kind = MedVar::Reg;
  Return.RegOff = getTargetRegInfo(Architecture).IntReturnReg;
  Return.SSAVer = 1;
  M.Blocks[3].Preds = {1, 2};
  M.Blocks[3].Phis = {{Joined, {{1, C(17)}, {2, C(23)}}}};
  M.Blocks[3].Ops = {operation(NdOp::STORE, 0x1300, {}, {C(0x8000), Joined}),
                     operation(NdOp::LOAD, 0x1304, Loaded, {C(0x8000)}),
                     operation(NdOp::COPY, 0x1308, Return, {Loaded}),
                     operation(NdOp::RETURN, 0x130c, {}, {Return})};
  JumpTable Table;
  Table.InsnAddr = 0x1000;
  Table.Targets = {0x1100, 0x1200};
  Table.CaseLabels = {0, 1};
  MedToHighConverter Converter;
  M.JumpTables = {Table};
  const auto F = Converter.convert(M, Architecture);
  unsigned Stores = 0;
  walkStmts(F.Body,
            [&](const HighStmt &S) { Stores += S.Kind == StmtKind::Store; });
  EXPECT_GE(Stores, 1u);
  for (uint64_t Condition : {0u, 1u}) {
    SCOPED_TRACE(Condition);
    EXPECT_NO_THROW(
        EXPECT_EQ(execute(F, Condition, true), Condition ? 23u : 17u));
  }
}

TEST(HighControlFlowSemantics, FlagPhisKeepTheirReachingDefinitions) {
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    const auto &TRI = getTargetRegInfo(Architecture);
    MedFunc Med;
    Med.Entry = 0x1000;
    Med.Name = "flag_phi";
    Med.ReturnType = NdType::makeInt(8, false);
    auto Input = machineValue(0, Architecture);
    Input.Kind = MedVar::Param;
    Input.RegOff = TRI.IntParamRegs[0];
    Med.Params = {Input};
    auto Incoming = machineValue(1, Architecture);
    Incoming.Kind = MedVar::Flag;
    Incoming.Size = 1;
    Incoming.RegOff = TRI.FlagZF;
    auto Joined = Incoming;
    Joined.SSAVer = 1;
    auto TrueReturn = machineValue(2, Architecture);
    TrueReturn.Kind = MedVar::Reg;
    TrueReturn.RegOff = TRI.IntReturnReg;
    auto FalseReturn = TrueReturn;
    FalseReturn.Id = 3;
    FalseReturn.SSAVer = 1;
    auto C = [](uint64_t Value) { return MedVar::makeConst(Value, 8); };

    Med.Blocks.resize(4);
    for (int I = 0; I != 4; ++I) {
      Med.Blocks[I].Id = I;
      Med.Blocks[I].StartAddr = 0x1000 + I * 0x100;
      Med.Blocks[I].EndAddr = Med.Blocks[I].StartAddr + 0x10;
    }
    Med.Blocks[0].Succs = {1};
    Med.Blocks[0].Ops = {
        operation(NdOp::INT_EQUAL, 0x1000, Incoming, {Input, C(0)}),
        operation(NdOp::BRANCH, 0x1004, {}, {C(0x1100)})};
    Med.Blocks[1].Preds = {0};
    Med.Blocks[1].Succs = {2, 3};
    Med.Blocks[1].Phis = {{Joined, {{0, Incoming}}}};
    Med.Blocks[1].Ops = {
        operation(NdOp::COND_BR, 0x1100, {}, {C(0x1200), Joined})};
    Med.Blocks[2].Preds = {1};
    Med.Blocks[2].Ops = {operation(NdOp::COPY, 0x1200, TrueReturn, {C(1)}),
                         operation(NdOp::RETURN, 0x1204, {}, {TrueReturn})};
    Med.Blocks[3].Preds = {1};
    Med.Blocks[3].Ops = {operation(NdOp::COPY, 0x1300, FalseReturn, {C(0)}),
                         operation(NdOp::RETURN, 0x1304, {}, {FalseReturn})};

    const auto Function = MedToHighConverter().convert(Med, Architecture);
    const auto Flow = analyzeHighSourceFlow(Function, true);
    EXPECT_TRUE(Flow.Complete);
    EXPECT_TRUE(Flow.Items.empty());
    EXPECT_EQ(execute(Function, 0), 1U);
    EXPECT_EQ(execute(Function, 7), 0U);
  }
}

TEST(HighControlFlowSemantics, ConditionalFalseEdgeKeepsNonlexicalSuccessor) {
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    MedFunc Med;
    Med.Entry = 0x1000;
    Med.Name = "nonlexical_false_edge";
    Med.ReturnType = NdType::makeInt(8, false);
    auto Input = machineValue(0, Architecture);
    Input.Kind = MedVar::Param;
    Input.RegOff = getTargetRegInfo(Architecture).IntParamRegs[0];
    Med.Params = {Input};
    auto First = machineValue(1, Architecture);
    auto Second = machineValue(2, Architecture);
    auto Zero = machineValue(3, Architecture);
    auto Bits = machineValue(4, Architecture);
    auto Join = machineValue(5, Architecture);
    auto Updated = machineValue(6, Architecture);
    auto Result = machineValue(7, Architecture);
    auto Return = machineValue(8, Architecture);
    Return.Kind = MedVar::Reg;
    Return.RegOff = getTargetRegInfo(Architecture).IntReturnReg;
    auto C = [](uint64_t Value) { return MedVar::makeConst(Value, 8); };
    Med.Blocks.resize(5);
    for (int I = 0; I < 5; ++I) {
      Med.Blocks[I].Id = I;
      Med.Blocks[I].StartAddr = 0x1000 + I * 0x100;
      Med.Blocks[I].EndAddr = Med.Blocks[I].StartAddr + 0x20;
    }
    Med.Blocks[0].Succs = {1, 2};
    Med.Blocks[0].Ops = {
        operation(NdOp::INT_AND, 0x1000, First, {Input, C(2)}),
        operation(NdOp::INT_AND, 0x1004, Second, {Input, C(1)}),
        operation(NdOp::COND_BR, 0x1008, {}, {C(0x1200), First})};
    Med.Blocks[1].Preds = {0};
    Med.Blocks[1].Succs = {4, 3};
    Med.Blocks[1].Ops = {
        operation(NdOp::COPY, 0x1100, Zero, {C(0)}),
        operation(NdOp::COND_BR, 0x1104, {}, {C(0x1300), Second})};
    Med.Blocks[2].Preds = {0};
    Med.Blocks[2].Succs = {4, 3};
    Med.Blocks[2].Ops = {
        operation(NdOp::COPY, 0x1200, Bits, {C(2048)}),
        operation(NdOp::COND_BR, 0x1204, {}, {C(0x1300), Second})};
    Med.Blocks[3].Preds = {1, 2};
    Med.Blocks[3].Succs = {4};
    Med.Blocks[3].Phis = {{Join, {{1, Zero}, {2, Bits}}}};
    Med.Blocks[3].Ops = {
        operation(NdOp::INT_ADD, 0x1300, Updated, {Join, C(0x80000)})};
    Med.Blocks[4].Preds = {1, 2, 3};
    Med.Blocks[4].Phis = {{Result, {{1, Zero}, {2, Bits}, {3, Updated}}}};
    Med.Blocks[4].Ops = {operation(NdOp::COPY, 0x1400, Return, {Result}),
                         operation(NdOp::RETURN, 0x1404, {}, {Return})};
    for (bool ReverseSuccessors : {false, true}) {
      auto Variant = Med;
      if (ReverseSuccessors)
        for (auto &Block : Variant.Blocks)
          std::reverse(Block.Succs.begin(), Block.Succs.end());
      const auto Function = MedToHighConverter().convert(Variant, Architecture);
      for (uint64_t Value = 0; Value < 16; ++Value)
        EXPECT_EQ(execute(Function, Value),
                  (Value & 2 ? 2048u : 0u) + (Value & 1 ? 0x80000u : 0u))
            << "reverse successors=" << ReverseSuccessors << " input=" << Value;
    }
  }
}

TEST(HighControlFlowSemantics, LayoutBackwardJoinDoesNotBecomeALoop) {
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    MedFunc Med;
    Med.Entry = 0x1000;
    Med.Name = "late_branch_shared_return";
    Med.ReturnType = NdType::makeInt(8, false);
    auto Input = machineValue(0, Architecture);
    Input.Kind = MedVar::Param;
    Input.RegOff = getTargetRegInfo(Architecture).IntParamRegs[0];
    Med.Params = {Input};
    auto Updated = machineValue(1, Architecture);
    auto Joined = machineValue(2, Architecture);
    auto Return = machineValue(3, Architecture);
    Return.Kind = MedVar::Reg;
    Return.RegOff = getTargetRegInfo(Architecture).IntReturnReg;
    auto C = [](uint64_t Value) { return MedVar::makeConst(Value, 8); };
    Med.Blocks.resize(3);
    for (int I = 0; I < 3; ++I) {
      Med.Blocks[I].Id = I;
      Med.Blocks[I].StartAddr = 0x1000 + I * 0x100;
      Med.Blocks[I].EndAddr = Med.Blocks[I].StartAddr + 0x10;
    }
    Med.Blocks[0].Succs = {1, 2};
    Med.Blocks[0].Ops = {
        operation(NdOp::COND_BR, 0x1000, {}, {C(0x1200), Input})};
    Med.Blocks[1].Preds = {0, 2};
    Med.Blocks[1].Phis = {{Joined, {{0, C(7)}, {2, Updated}}}};
    Med.Blocks[1].Ops = {operation(NdOp::COPY, 0x1100, Return, {Joined}),
                         operation(NdOp::RETURN, 0x1104, {}, {Return})};
    Med.Blocks[2].Preds = {0};
    Med.Blocks[2].Succs = {1};
    Med.Blocks[2].Ops = {
        operation(NdOp::INT_ADD, 0x1200, Updated, {Input, C(9)}),
        operation(NdOp::BRANCH, 0x1204, {}, {C(0x1100)})};
    for (bool ReverseSuccessors : {false, true}) {
      auto Variant = Med;
      if (ReverseSuccessors)
        std::reverse(Variant.Blocks[0].Succs.begin(),
                     Variant.Blocks[0].Succs.end());
      auto F = MedToHighConverter().convert(Variant, Architecture);
      std::function<void(const std::vector<HighStmt> &)> Check =
          [&](const auto &Body) {
            for (const auto &S : Body) {
              EXPECT_NE(S.Kind, StmtKind::While);
              EXPECT_NE(S.Kind, StmtKind::DoWhile);
              Check(S.Body);
              Check(S.ElseBody);
            }
          };
      Check(F.Body);
      for (uint64_t Value : {UINT64_C(0), UINT64_C(1), UINT64_C(37),
                             UINT64_C(0x8000000000000000), UINT64_MAX})
        EXPECT_EQ(execute(F, Value), Value ? Value + 9 : 7);
    }
  }
}

TEST(HighControlFlowSemantics, JoinUpdatesDoNotInventEntryValuesForArmLoads) {
  // A shared return sits before some of its predecessors in layout order.
  // Each arm loads its own base before updating the return PHI. An update
  // `joined = loaded + k` does not permit reading `loaded` before that arm.
  for (const auto Architecture : {Arch::AArch64, Arch::X64}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    MedFunc Med;
    Med.Entry = 0x1000;
    Med.Name = "branch_local_load_join";
    Med.ReturnType = NdType::makeInt(8, false);
    auto Input = machineValue(0, Architecture);
    Input.Kind = MedVar::Param;
    Input.RegOff = getTargetRegInfo(Architecture).IntParamRegs[0];
    Med.Params = {Input};
    auto First = machineValue(1, Architecture);
    auto Second = machineValue(2, Architecture);
    auto Payload = machineValue(3, Architecture);
    auto Joined = machineValue(4, Architecture);
    auto Return = machineValue(5, Architecture);
    Return.Kind = MedVar::Reg;
    Return.RegOff = getTargetRegInfo(Architecture).IntReturnReg;
    Return.SSAVer = 1;
    auto C = [](uint64_t Value) { return MedVar::makeConst(Value, 8); };
    Med.Blocks.resize(6);
    for (int I = 0; I < 6; ++I) {
      Med.Blocks[I].Id = I;
      Med.Blocks[I].StartAddr = 0x1000 + I * 0x100;
      Med.Blocks[I].EndAddr = Med.Blocks[I].StartAddr + 0x20;
    }
    Med.Blocks[0].Succs = {1, 2};
    Med.Blocks[0].Ops = {
        operation(NdOp::INT_ADD, 0x1000, Payload, {Input, C(71)}),
        operation(NdOp::STORE, 0x1004, {}, {C(0x8000), Payload}),
        operation(NdOp::INT_AND, 0x1008, First, {Input, C(1)}),
        operation(NdOp::INT_AND, 0x100c, Second, {Input, C(2)}),
        operation(NdOp::COND_BR, 0x1010, {}, {C(0x1100), First})};
    Med.Blocks[2].Preds = {0};
    Med.Blocks[2].Succs = {4, 5};
    Med.Blocks[2].Ops = {
        operation(NdOp::COND_BR, 0x1200, {}, {C(0x1400), Second})};
    for (int I : {1, 4, 5}) {
      auto Loaded = machineValue(10 + I, Architecture);
      auto Updated = machineValue(20 + I, Architecture);
      auto &Block = Med.Blocks[I];
      Block.Preds = {I == 1 ? 0 : 2};
      Block.Ops = {operation(NdOp::LOAD, Block.StartAddr, Loaded, {C(0x8000)}),
                   operation(NdOp::INT_ADD, Block.StartAddr + 4, Updated,
                             {Loaded, C(I == 1   ? 9
                                        : I == 4 ? 22
                                                 : 35)})};
      if (I == 5) {
        auto FinalReturn = Return;
        FinalReturn.SSAVer = 2;
        Block.Ops.push_back(
            operation(NdOp::COPY, Block.StartAddr + 8, FinalReturn, {Updated}));
        Block.Ops.push_back(
            operation(NdOp::RETURN, Block.StartAddr + 12, {}, {FinalReturn}));
      } else {
        Block.Succs = {3};
        Block.Ops.push_back(
            operation(NdOp::BRANCH, Block.StartAddr + 8, {}, {C(0x1300)}));
      }
    }
    Med.Blocks[3].Preds = {1, 4};
    Med.Blocks[3].Phis = {{Joined,
                           {{1, machineValue(21, Architecture)},
                            {4, machineValue(24, Architecture)}}}};
    Med.Blocks[3].Ops = {operation(NdOp::COPY, 0x1300, Return, {Joined}),
                         operation(NdOp::RETURN, 0x1304, {}, {Return})};
    const auto High = MedToHighConverter().convert(Med, Architecture);
    const auto Flow = analyzeHighSourceFlow(High, true);
    ASSERT_TRUE(Flow.Complete);
    EXPECT_TRUE(Flow.Items.empty());
    for (uint64_t Value : {0ULL, 1ULL, 2ULL, 3ULL, 91ULL, ~0ULL}) {
      SCOPED_TRACE(Value);
      const uint64_t Expected = Value + 71 +
                                (Value & 1   ? 9
                                 : Value & 2 ? 22
                                             : 35);
      EXPECT_NO_THROW(EXPECT_EQ(execute(High, Value, true), Expected));
    }
  }
}

TEST(HighControlFlowSemantics, EarlyReturnMovesItsCompletePhiEdgePrefix) {
  for (va_t CopyAddress : {0U, 0x1000U, 0x1004U}) {
    HighFunc F;
    auto Copy = assign(CopyAddress, 1, 7);
    Copy.IsPhiCopy = true;
    F.Body = {conditional(0x1000, 0x1030), Copy, result(0x1010, local(1)),
              assign(0x1030, 1, 9), result(0x1034, local(1))};
    ASSERT_EQ(execute(F, 0), 7U);
    ASSERT_EQ(execute(F, 1), 9U);
    structureIfElse(F, 4);
    EXPECT_EQ(execute(F, 0), 7U);
    EXPECT_EQ(execute(F, 1), 9U);
    ASSERT_EQ(F.Body.front().Kind, StmtKind::If);
    ASSERT_FALSE(F.Body.front().Body.empty());
    EXPECT_TRUE(F.Body.front().Body.front().IsPhiCopy);
  }
}

TEST(HighControlFlowSemantics, EarlyReturnKeepsTransferPastOtherBranchEntries) {
  HighFunc F;
  auto First = conditional(0x1000, 0x1030);
  First.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(0, 8));
  auto Second = conditional(0x1010, 0x1040);
  Second.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(1, 8));
  F.Body = {First, Second, result(0x1020, HighExpr::makeConst(30, 8)),
            result(0x1030, HighExpr::makeConst(10, 8)),
            result(0x1040, HighExpr::makeConst(20, 8))};
  for (unsigned Passes : {1U, 4U, 16U}) {
    auto Structured = F;
    structureIfElse(Structured, Passes);
    for (uint64_t Input : {0U, 1U, 2U, 3U})
      EXPECT_EQ(execute(Structured, Input), execute(F, Input)) << Passes;
  }
}

TEST(HighControlFlowSemantics, ATestOfOneFieldDoesNotDecideATestOfAnother) {
  // A call returns {ok, err} in one record. `err == 0` says nothing about
  // ok's low byte, so the inner test keeps both of its arms.
  auto Layout = NdType::makeStruct(
      {NdType::makeInt(4, false), NdType::makeInt(4, false)});
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = 0;
  V.Size = 8;
  auto Record = HighExpr::makeVar(V, Layout);
  auto Ok = HighExpr::makeRecordField(Record, 0, 4);
  auto Err = HighExpr::makeRecordField(Record, 4, 4);
  ASSERT_EQ(Ok->Kind, ExprKind::Field);
  ASSERT_EQ(Err->Kind, ExprKind::Field);
  auto OkByte =
      HighExpr::makeBinop(NdOp::SUBBYTES, Ok, HighExpr::makeConst(0, 4));
  OkByte->Type = NdType::makeInt(1, false);

  HighStmt Inner;
  Inner.Kind = StmtKind::IfElse;
  Inner.Addr = 0x1004;
  Inner.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, OkByte,
                                   HighExpr::makeConst(0, 1));
  Inner.Body = {result(0x1008, HighExpr::makeConst(1, 8))};
  Inner.ElseBody = {result(0x1010, HighExpr::makeConst(2, 8))};
  HighStmt Outer;
  Outer.Kind = StmtKind::IfElse;
  Outer.Addr = 0x1000;
  Outer.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, Err, HighExpr::makeConst(0, 4));
  Outer.Body = {Inner};
  Outer.ElseBody = {result(0x1020, HighExpr::makeConst(3, 8))};
  HighFunc F;
  F.Entry = 0x1000;
  F.Body = {Outer};

  const std::array<std::pair<uint64_t, uint64_t>, 4> Cases{
      {{1, 1}, {0, 2}, {0x100, 2}, {UINT64_C(0x100000001), 3}}};
  for (const auto &[Input, Expected] : Cases)
    ASSERT_EQ(execute(F, Input, true), Expected) << Input;
  invertSkipGotos(F);
  for (const auto &[Input, Expected] : Cases)
    EXPECT_EQ(execute(F, Input, true), Expected) << Input;
}

TEST(HighControlFlowSemantics, ATestOfAWordDoesNotDecideATestOfItsLowByte) {
  // A nonzero word can have a zero low byte, so `x != 0` does not make
  // `(uint8_t)x != 0` hold. The reverse implication is sound but unneeded.
  auto LowByte =
      HighExpr::makeBinop(NdOp::SUBBYTES, local(0), HighExpr::makeConst(0, 4));
  LowByte->Type = NdType::makeInt(1, false);
  HighStmt Inner;
  Inner.Kind = StmtKind::If;
  Inner.Addr = 0x1004;
  Inner.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, LowByte,
                                   HighExpr::makeConst(0, 1));
  Inner.Body = {result(0x1008, HighExpr::makeConst(1, 8))};
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Addr = 0x1000;
  Outer.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(0),
                                   HighExpr::makeConst(0, 8));
  Outer.Body = {Inner};
  HighFunc F;
  F.Entry = 0x1000;
  F.Body = {Outer, result(0x1020, HighExpr::makeConst(3, 8))};

  const std::array<std::pair<uint64_t, uint64_t>, 3> Cases{
      {{0, 3}, {1, 1}, {0x100, 3}}};
  for (const auto &[Input, Expected] : Cases)
    ASSERT_EQ(execute(F, Input, true), Expected) << Input;
  invertSkipGotos(F);
  for (const auto &[Input, Expected] : Cases)
    EXPECT_EQ(execute(F, Input, true), Expected) << Input;
}

TEST(HighControlFlowSemantics, NearbyNestedFallthroughKeepsExactGotoTarget) {
  HighFunc F;
  F.Entry = 0x1000;
  HighStmt Inner;
  Inner.Kind = StmtKind::IfElse;
  Inner.Addr = 0x1010;
  Inner.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(1, 8));
  Inner.Body = {result(0x1014, HighExpr::makeConst(3, 8))};
  Inner.ElseBody = {jump(0x1018, 0x1048)};
  HighStmt Outer;
  Outer.Kind = StmtKind::IfElse;
  Outer.Addr = F.Entry;
  Outer.Cond = local(0);
  Outer.Body = {Inner};
  Outer.ElseBody = {result(0x1008, HighExpr::makeConst(4, 8))};
  F.Body = {Outer, result(0x1040, HighExpr::makeConst(1, 8)),
            result(0x1048, HighExpr::makeConst(2, 8))};

  ASSERT_EQ(execute(F, 0, true), 4U);
  ASSERT_EQ(execute(F, 1, true), 3U);
  ASSERT_EQ(execute(F, 2, true), 2U);
  invertSkipGotos(F);
  EXPECT_EQ(execute(F, 0, true), 4U);
  EXPECT_EQ(execute(F, 1, true), 3U);
  EXPECT_EQ(execute(F, 2, true), 2U);
}

TEST(HighControlFlowSemantics,
     SameTargetGuardsKeepDistinctPredicateCallsAndLaterValueUse) {
  HighFunc F;
  F.Entry = 0x1000;
  F.ReturnType = NdType::makeInt(8);
  auto Store = [](va_t Address, va_t Slot, ExprPtr Value) {
    HighStmt S;
    S.Kind = StmtKind::Store;
    S.Addr = Address;
    S.StoreAddr = HighExpr::makeConst(Slot, 8);
    S.StoreVal = std::move(Value);
    return S;
  };
  auto Observe = [](va_t Slot) {
    auto Call = HighExpr::makeCall(
        "observe", 0,
        {HighExpr::makeConst(0, 8), HighExpr::makeConst(Slot, 8)});
    Call->Type = NdType::makeInt(8);
    return Call;
  };
  auto FirstCall = assign(0x1008, 1, 0);
  FirstCall.Val = Observe(0x2000);
  auto FirstGuard = conditional(0x100c, 0x1040);
  FirstGuard.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(1), HighExpr::makeConst(0, 8));
  auto SecondCall = assign(0x1010, 2, 0);
  SecondCall.Val = Observe(0x2008);
  auto SecondGuard = conditional(0x1014, 0x1040);
  SecondGuard.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(2), HighExpr::makeConst(0, 8));
  F.Body = {Store(0x1000, 0x2000, HighExpr::makeConst(1, 8)),
            Store(0x1004, 0x2008, local(0)),
            FirstCall,
            FirstGuard,
            SecondCall,
            SecondGuard,
            result(0x1018, local(2)),
            result(0x1040, HighExpr::makeConst(7, 8))};

  ASSERT_EQ(execute(F, 0, true), 7U);
  ASSERT_EQ(execute(F, 1, true), 1U);
  invertSkipGotos(F);
  EXPECT_EQ(execute(F, 0, true), 7U);
  EXPECT_EQ(execute(F, 1, true), 1U);
}

TEST(HighControlFlowSemantics, StoreBetweenNestedTestsKeepsTheInnerTest) {
  // Each block of a bounded loop tests a budget slot, decrements it and the
  // next block tests it again. Both tests load one slot, but the write between
  // them changes it, so the outer test proves nothing about the inner one. A
  // body that ends at the inner test and one with later work take different
  // nested-test folds. MedIR reuses a temporary for each reload, and a write
  // can be an assignment through its destination.
  for (bool LaterWork : {false, true})
    for (bool SameTemp : {false, true})
      for (bool AssignThrough : {false, true}) {
        SCOPED_TRACE(LaterWork);
        SCOPED_TRACE(SameTemp);
        SCOPED_TRACE(AssignThrough);
        HighFunc F;
        F.Entry = 0x1000;
        F.ReturnType = NdType::makeInt(8);
        auto Slot = [] { return HighExpr::makeConst(0x2000, 8); };
        auto Budget = [&] {
          return HighExpr::makeLoad(Slot(), NdType::makeInt(8));
        };
        auto Write = [&](va_t Address, ExprPtr Value) {
          HighStmt S;
          S.Addr = Address;
          if (AssignThrough) {
            S.Kind = StmtKind::Assign;
            S.Dst = Budget();
            S.Val = std::move(Value);
          } else {
            S.Kind = StmtKind::Store;
            S.StoreAddr = Slot();
            S.StoreVal = std::move(Value);
          }
          return S;
        };
        auto Temp = [&](bool Second) {
          MedVar V;
          V.Kind = MedVar::Temp;
          V.Id = Second && !SameTemp ? 2 : 1;
          V.SSAVer = Second ? 2 : 1;
          V.Size = 8;
          return HighExpr::makeVar(V);
        };
        auto Read = [&](va_t Address, bool Second) {
          auto S = assign(Address, 0, 0);
          S.Dst = Temp(Second);
          S.Val = Budget();
          return S;
        };
        auto NonZero = [&](bool Second) {
          return HighExpr::makeBinop(NdOp::INT_NOTEQUAL, Temp(Second),
                                     HighExpr::makeConst(0, 8));
        };
        HighStmt Inner;
        Inner.Kind = StmtKind::If;
        Inner.Addr = 0x1014;
        Inner.Cond = NonZero(true);
        Inner.Body = {result(0x1018, HighExpr::makeConst(1, 8))};
        HighStmt Outer;
        Outer.Kind = StmtKind::If;
        Outer.Addr = 0x1008;
        Outer.Cond = NonZero(false);
        Outer.Body = {
            Write(0x100c, HighExpr::makeBinop(NdOp::INT_SUB, Temp(false),
                                              HighExpr::makeConst(1, 8))),
            Read(0x1010, true), Inner};
        if (LaterWork)
          Outer.Body.push_back(result(0x101c, HighExpr::makeConst(2, 8)));
        F.Body = {Write(0x1000, local(0)), Read(0x1004, false), Outer,
                  result(0x1040, HighExpr::makeConst(0, 8))};

        const uint64_t Expected[] = {0, LaterWork ? 2U : 0U, 1, 1};
        for (uint64_t Input = 0; Input != 4; ++Input)
          ASSERT_EQ(execute(F, Input), Expected[Input]);
        structureIfElse(F, 10);
        for (uint64_t Input = 0; Input != 4; ++Input)
          EXPECT_EQ(execute(F, Input), Expected[Input]) << Input;
      }
}

TEST(HighControlFlowSemantics, InlinedElseJoinPreservesPhiCopyBeforeWork) {
  HighFunc F;
  F.Entry = 0x1000;
  F.ReturnType = NdType::makeInt(8);

  auto Phi = assign(0, 2, 23);
  Phi.IsPhiCopy = true;
  HighStmt Choice;
  Choice.Kind = StmtKind::IfElse;
  Choice.Addr = F.Entry;
  Choice.Cond = local(0);
  Choice.Body = {assign(0, 3, 11), jump(0, 0x3000)};
  Choice.ElseBody = {Phi, jump(0, 0x2000)};

  auto JoinWork = assign(0x2000, 3, 0);
  JoinWork.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(2), HighExpr::makeConst(5, 8));
  // The intervening return makes 0x2000 an exclusive jump target rather
  // than the next fallthrough statement of the conditional.
  F.Body = {Choice, result(0x1100, HighExpr::makeConst(99, 8)), JoinWork,
            jump(0x2004, 0x3000), result(0x3000, local(3))};
  ASSERT_EQ(execute(F, 0, true), 28U);
  ASSERT_EQ(execute(F, 1, true), 11U);

  invertSkipGotos(F);
  ASSERT_EQ(F.Body.front().Kind, StmtKind::IfElse);
  ASSERT_FALSE(F.Body.front().ElseBody.empty());
  EXPECT_TRUE(F.Body.front().ElseBody.front().IsPhiCopy);
  unsigned OldTransfers = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    OldTransfers += S.Kind == StmtKind::Goto && S.GotoTarget == 0x2000;
  });
  EXPECT_EQ(OldTransfers, 0U);
  EXPECT_EQ(execute(F, 0, true), 28U);
  EXPECT_EQ(execute(F, 1, true), 11U);
}

TEST(HighControlFlowSemantics, CheckingACallbackDoesNotReplaceItsReceiver) {
  // Both if (!fn) return; fn(device); and if (!ops) return;
  // ops->notify(device); pass the original argument, not the guard.
  MedVar Device;
  Device.Kind = MedVar::Param;
  Device.Id = 0;
  Device.Size = 8;
  const auto Type = NdType::makePtr(NdType::makeNamedRecord("device", 32));
  for (bool Table : {false, true}) {
    SCOPED_TRACE(Table);
    HighFunc F;
    F.Params = {{"device", Type}};
    auto Receiver = HighExpr::makeVar(Device, Type);
    const auto Field = [](ExprPtr Base) {
      return HighExpr::makeLoad(
          HighExpr::makeBinop(NdOp::INT_ADD, Base, HighExpr::makeConst(8, 8)),
          NdType::makeInt(8));
    };
    auto Checked = Table ? Field(Receiver) : local(1);
    auto Target = Table ? Field(Checked) : Checked;
    HighStmt Guard;
    Guard.Kind = StmtKind::If;
    Guard.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, Checked,
                                     HighExpr::makeConst(0, 8));
    Guard.Body = {result(0, nullptr)};
    HighStmt Invoke;
    Invoke.Kind = StmtKind::Call;
    Invoke.CallExpr = HighExpr::makeCall("indirect", 0, {Receiver});
    Invoke.CallExpr->IsIndirectCall = true;
    Invoke.CallExpr->IndirectTarget = Target;
    F.Body = {Guard, Invoke};
    invertSkipGotos(F);
    unsigned Calls = 0;
    walkStmts(F.Body, [&](const HighStmt &S) {
      if (S.Kind != StmtKind::Call)
        return;
      ++Calls;
      ASSERT_TRUE(S.CallExpr && S.CallExpr->IndirectTarget);
      ASSERT_EQ(S.CallExpr->Operands.size(), 1u);
      EXPECT_TRUE(S.CallExpr->IndirectTarget->structuralEq(*Target));
      EXPECT_EQ(S.CallExpr->Operands.front()->Var, Device);
    });
    EXPECT_EQ(Calls, 1u);
  }
}

TEST(HighControlFlowSemantics, ExternalSkipInvertKeepsTakenPhiCopy) {
  HighFunc F;
  F.Entry = 0x1000;
  auto Branch = conditional(0x1000, 0x1040);
  auto TakenCopy = assign(0x1000, 1, 7);
  TakenCopy.IsPhiCopy = true;
  Branch.Body.insert(Branch.Body.begin(), std::move(TakenCopy));
  F.Body = {Branch, assign(0x1010, 1, 9), jump(0x1014, 0x1030),
            result(0x1030, local(1)), result(0x1040, local(1))};

  ASSERT_EQ(execute(F, 0), 9U);
  ASSERT_EQ(execute(F, 1), 7U);
  invertSkipGotos(F);
  EXPECT_EQ(execute(F, 0), 9U);
  EXPECT_EQ(execute(F, 1), 7U);
}

TEST(HighControlFlowSemantics, SameTargetSkipKeepsTakenPhiCopy) {
  HighFunc F;
  F.Entry = 0x1000;
  F.ReturnType = NdType::makeInt(8);
  auto Choice = conditional(0x1000, 0x1040);
  auto TakenCopy = assign(0, 1, 7);
  TakenCopy.IsPhiCopy = true;
  Choice.Body.insert(Choice.Body.begin(), TakenCopy);
  HighStmt Store;
  Store.Kind = StmtKind::Store;
  Store.Addr = 0x1010;
  Store.StoreAddr = HighExpr::makeConst(0x2000, 8);
  Store.StoreVal = HighExpr::makeConst(1, 8);
  auto OtherCopy = assign(0, 1, 9);
  OtherCopy.IsPhiCopy = true;
  F.Body = {Choice, Store, OtherCopy, jump(0x1018, 0x1040),
            result(0x1040, local(1))};

  ASSERT_EQ(execute(F, 0, true), 9U);
  ASSERT_EQ(execute(F, 1, true), 7U);
  invertSkipGotos(F);
  EXPECT_EQ(execute(F, 0, true), 9U);
  EXPECT_EQ(execute(F, 1, true), 7U);
}

TEST(HighControlFlowSemantics, ExternalSkipInvertKeepsSharedTailEntry) {
  HighFunc F;
  F.Entry = 0x1000;
  auto Shared = assign(0x1020, 1, 0);
  Shared.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
  F.Body = {assign(0x1000, 1, 0), conditional(0x1004, 0x1040),
            assign(0x1010, 1, 5), Shared,
            jump(0x1024, 0x1030), result(0x1030, local(1)),
            jump(0x1040, 0x1020)};

  ASSERT_EQ(execute(F, 0, true), 6U);
  ASSERT_EQ(execute(F, 1, true), 1U);
  invertSkipGotos(F);
  EXPECT_EQ(execute(F, 0, true), 6U);
  EXPECT_EQ(execute(F, 1, true), 1U);
}

TEST(HighControlFlowSemantics, Arm64NestedCleanupKeepsOuterJoinValue) {
  HighFunc F;
  F.Entry = 0x1000;
  auto Store = HighStmt{};
  Store.Kind = StmtKind::Store;
  Store.Addr = 0x1014;
  Store.StoreAddr = HighExpr::makeConst(0x2000, 8);
  Store.StoreVal = HighExpr::makeConst(42, 8);
  auto Load = assign(0x1018, 1, 0);
  Load.Val =
      HighExpr::makeLoad(HighExpr::makeConst(0x2000, 8), NdType::makeInt(8));
  HighStmt Inner;
  Inner.Kind = StmtKind::If;
  Inner.Addr = 0x1020;
  Inner.Cond = local(2);
  Inner.Body = {assign(0x1024, 3, 1)};
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Addr = 0x1010;
  Outer.Cond = local(0);
  Outer.Body = {Store, Load, Inner};
  F.Body = {assign(0x1000, 1, 0), assign(0x1004, 2, 1), Outer,
            result(0x1040, local(1))};
  MedFunc Med;
  Med.CC = CallingConv::ARM_AAPCS;

  ASSERT_EQ(execute(F, 0), 0U);
  ASSERT_EQ(execute(F, 1), 42U);
  structureIfElse(F, 8, &Med);
  EXPECT_EQ(execute(F, 0), 0U);
  EXPECT_EQ(execute(F, 1), 42U);
}

TEST(HighControlFlowSemantics, MultiEntryCycleKeepsExplicitTransfers) {
  HighFunc F;
  F.Entry = 0x1000;
  F.Body = {conditional(0x1000, 0x1020), assign(0x1010, 1, 7),
            assign(0x1014, 0, 0),        jump(0x1018, 0x1020),
            conditional(0x1020, 0x1010), result(0x1030, local(1))};
  MedFunc Med;
  Med.Entry = F.Entry;
  Med.Blocks.resize(4);
  for (int I = 0; I < 4; ++I) {
    Med.Blocks[I].Id = I;
    Med.Blocks[I].StartAddr = 0x1000 + I * 0x10;
  }
  Med.Blocks[0].Succs = {1, 2};
  Med.Blocks[1].Succs = {2};
  Med.Blocks[2].Succs = {1, 3};
  for (const auto &S : F.Body) {
    MedOp Op;
    Op.Addr = S.Addr;
    Med.Blocks[(S.Addr - 0x1000) / 0x10].Ops.push_back(Op);
  }
  for (uint64_t Input : {0U, 1U, 19U})
    ASSERT_EQ(execute(F, Input), 7U);
  detectAndConvertLoops(F, {}, Med, false);
  for (const auto &S : F.Body)
    EXPECT_NE(S.Kind, StmtKind::While);
  for (uint64_t Input : {0U, 1U, 19U})
    EXPECT_EQ(execute(F, Input), 7U);
}

TEST(HighControlFlowSemantics, BranchStoresKeepTheirObservableContinuation) {
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    MedFunc M;
    M.Entry = 0x1000;
    M.Name = "store_before_tail_call";
    M.ReturnType = NdType::makeInt(8, false);
    auto Input = machineValue(0, Architecture);
    Input.Kind = MedVar::Param;
    Input.RegOff = getTargetRegInfo(Architecture).IntParamRegs[0];
    M.Params = {Input};
    auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
    M.Blocks.resize(5);
    for (int I = 0; I < 5; ++I) {
      M.Blocks[I].Id = I;
      M.Blocks[I].StartAddr = 0x1000 + I * 0x100;
      M.Blocks[I].EndAddr = M.Blocks[I].StartAddr + 0x20;
    }
    M.Blocks[0].Succs = {1, 2};
    M.Blocks[0].Ops = {
        operation(NdOp::STORE, 0x1000, {}, {C(0x8000), C(5)}),
        operation(NdOp::COND_BR, 0x1004, {}, {C(0x1200), Input})};
    M.Blocks[1].Preds = {0};
    M.Blocks[1].Succs = {3};
    M.Blocks[1].Ops = {operation(NdOp::STORE, 0x1100, {}, {C(0x8000), C(17)}),
                       operation(NdOp::BRANCH, 0x1104, {}, {C(0x1300)})};
    M.Blocks[2].Preds = {0};
    M.Blocks[2].Succs = {4};
    M.Blocks[2].Ops = {operation(NdOp::BRANCH, 0x1200, {}, {C(0x1400)})};
    for (int I = 3; I < 5; ++I) {
      auto &B = M.Blocks[I];
      B.Preds = {I - 2};
      auto Observed = machineValue(I, Architecture);
      auto Return = machineValue(I + 2, Architecture);
      Return.SSAVer = I;
      Return.Kind = MedVar::Reg;
      Return.RegOff = getTargetRegInfo(Architecture).IntReturnReg;
      auto Call = operation(NdOp::CALL, B.StartAddr, Observed,
                            {C(0x2000), C(0), C(0x8000)});
      auto Hint = std::make_shared<SourceCallTypeHint>();
      Hint->Signature.ReturnType = M.ReturnType;
      Hint->Signature.Parameters = {
          {"unused", M.ReturnType, {}},
          {"address", NdType::makePtr(M.ReturnType), {}}};
      Call.SourceCallHint = Hint;
      B.Ops = {Call,
               operation(NdOp::INT_ADD, B.StartAddr + 4, Return,
                         {Observed, C((I - 2) * 100)}),
               operation(NdOp::RETURN, B.StartAddr + 8, {}, {Return})};
    }
    const std::map<va_t, std::string> Names{{0x2000, "observe"}};
    for (bool ReverseSuccessors : {false, true}) {
      auto Variant = M;
      if (ReverseSuccessors)
        std::reverse(Variant.Blocks[0].Succs.begin(),
                     Variant.Blocks[0].Succs.end());
      MedToHighConverter Converter;
      Converter.setFuncNames(&Names);
      auto F = Converter.convert(Variant, Architecture);
      EXPECT_EQ(execute(F, 0), 117u);
      EXPECT_EQ(execute(F, 1), 205u);
    }
  }
}

TEST(HighControlFlowSemantics, TableCallKeepsTheSelectedEntry) {
  // `fns[i % 3](x)` in a non-PIE build loads its target from
  // `fns(,%rdi,8)`. The table's symbol names the first slot only: a call by
  // that name would drop the index. One constant slot, `rip + disp` folded
  // in two addends, still names the pointer it holds.
  const Arch Architecture = Arch::X64;
  const std::map<va_t, std::string> Names{{0x404040, "fns"}};
  auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
  auto callIn = [](const HighFunc &F) -> ExprPtr {
    for (const HighStmt &S : F.Body) {
      if (S.Kind == StmtKind::Call && S.CallExpr)
        return S.CallExpr;
      if (S.Kind == StmtKind::Assign && S.Val && S.Val->Kind == ExprKind::Call)
        return S.Val;
    }
    return nullptr;
  };
  for (bool Indexed : {true, false}) {
    SCOPED_TRACE(Indexed);
    MedFunc M;
    M.Entry = 0x1000;
    M.Name = "table_call";
    M.ReturnType = NdType::makeVoid();
    auto Input = machineValue(0, Architecture);
    Input.Kind = MedVar::Param;
    Input.RegOff = getTargetRegInfo(Architecture).IntParamRegs[0];
    M.Params = {Input};
    const auto Offset = machineValue(1, Architecture);
    const auto Slot = machineValue(2, Architecture);
    const auto Target = machineValue(3, Architecture);
    M.Blocks.resize(1);
    M.Blocks[0].Id = 0;
    M.Blocks[0].StartAddr = 0x1000;
    M.Blocks[0].EndAddr = 0x1020;
    M.Blocks[0].Ops = {
        operation(NdOp::INT_MULT, 0x1000, Offset, {Input, C(8)}),
        Indexed
            ? operation(NdOp::INT_ADD, 0x1004, Slot, {Offset, C(0x404040)})
            : operation(NdOp::INT_ADD, 0x1004, Slot, {C(0x404000), C(0x40)}),
        operation(NdOp::LOAD, 0x1004, Target, {Slot}),
        operation(NdOp::INDIR_CALL, 0x100c, {}, {Target}),
        operation(NdOp::RETURN, 0x1010, {}, {})};
    MedToHighConverter Converter;
    Converter.setFuncNames(&Names);
    const auto F = Converter.convert(M, Architecture);
    const ExprPtr Call = callIn(F);
    ASSERT_TRUE(Call);
    EXPECT_EQ(Call->IsIndirectCall, Indexed);
    if (Indexed)
      EXPECT_TRUE(Call->IndirectTarget);
    else
      EXPECT_EQ(Call->CallTarget, "fns");
  }
}

TEST(HighControlFlowSemantics, SlotCallGoesThroughThePointerItHolds) {
  // x86 lifts `call [rip+disp]` as an INDIR_CALL of the slot address. A
  // symbol on a data slot names the variable, `int (*handler)(int)`, not the
  // callee: calling it by name would run the variable. A bound import slot
  // names its import, and a constant folded into `call rax` that lands in
  // code is the callee itself. A slot spelled as an import that holds the
  // image's own code is still a variable.
  const Arch Architecture = Arch::X64;
  BinaryImage Image;
  Image.Format = BinaryFormat::ELF;
  Image.Arch = Architecture;
  Image.Bits = Bitness::Bits64;
  Segment Code;
  Code.VA = 0x401000;
  Code.Size = Code.FileSz = 0x100;
  Code.Data.resize(0x100);
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Image.Segments.push_back(Code);
  Segment Data;
  Data.VA = 0x404000;
  Data.Size = Data.FileSz = 0x100;
  Data.Data.resize(0x100);
  Data.Flags = SegmentFlags::Readable | SegmentFlags::Writable;
  Image.Segments.push_back(Data);
  Symbol Handler;
  Handler.Name = "handler";
  Handler.Addr = 0x404018;
  Image.Symbols.push_back(Handler);
  Symbol Target;
  Target.Name = "target";
  Target.Addr = 0x401060;
  Image.Symbols.push_back(Target);
  Import Bound;
  Bound.Name = "puts";
  Bound.IATAddr = 0x404020;
  Image.Imports.push_back(Bound);
  // An ELF GLOB_DAT slot, and one that holds `import + 8`.
  ASSERT_TRUE(Image.recordImportStorageSlot(0x404028, "__libc_start_main", 0,
                                            ImportStorageEvidence::LoaderBind));
  ASSERT_TRUE(Image.recordImportStorageSlot(0x404030, "table", 8,
                                            ImportStorageEvidence::LoaderBind));
  // An unnamed API-set directory entry named by its slot symbol, and a slot
  // only the linker's `__imp_` symbol identifies.
  Import Unnamed;
  Unnamed.Module = "ext-ms-win-fs-clfs-l1-1-0.dll";
  Unnamed.IATAddr = 0x404038;
  Image.Imports.push_back(Unnamed);
  Symbol UnnamedSlot;
  UnnamedSlot.Name = "ClfsLsnInvalid";
  UnnamedSlot.Addr = 0x404038;
  Image.Symbols.push_back(UnnamedSlot);
  Symbol LinkerSlot;
  LinkerSlot.Name = "__imp_ZwClose";
  LinkerSlot.Addr = 0x404040;
  Image.Symbols.push_back(LinkerSlot);
  // MinGW's own `__imp_X` variables, initialized to the function the runtime
  // supplies in place of an import: one the loader relocates, and one a fixed
  // image holds as is.
  for (va_t Slot : {0x404048U, 0x404050U}) {
    Symbol Variable;
    Variable.Name = "__imp___acrt_iob_func";
    Variable.Addr = Slot;
    Image.Symbols.push_back(Variable);
    for (unsigned I = 0; I < 8; ++I)
      Image.Segments[1].Data[Slot - 0x404000 + I] =
          static_cast<uint8_t>(uint64_t{0x401060} >> (8 * I));
  }
  Image.CodePtrRelocSlots.insert(0x404048);
  auto callIn = [](const HighFunc &F) -> ExprPtr {
    for (const HighStmt &S : F.Body) {
      if (S.Kind == StmtKind::Call && S.CallExpr)
        return S.CallExpr;
      if (S.Kind == StmtKind::Assign && S.Val && S.Val->Kind == ExprKind::Call)
        return S.Val;
    }
    return nullptr;
  };
  const std::map<va_t, std::string> Named{{0x404020, "puts"},
                                          {0x404028, "__libc_start_main"},
                                          {0x404038, "ClfsLsnInvalid"},
                                          {0x404040, "__imp_ZwClose"},
                                          {0x401060, "target"}};
  for (va_t Constant : {0x404018U, 0x404020U, 0x404028U, 0x404030U, 0x404038U,
                        0x404040U, 0x404048U, 0x404050U, 0x401060U}) {
    SCOPED_TRACE(Constant);
    MedFunc M;
    M.Entry = 0x401000;
    M.Name = "slot_call";
    M.ReturnType = NdType::makeVoid();
    M.Blocks.resize(1);
    M.Blocks[0].Id = 0;
    M.Blocks[0].StartAddr = 0x401000;
    M.Blocks[0].EndAddr = 0x401010;
    M.Blocks[0].Ops = {operation(NdOp::INDIR_CALL, 0x401000, {},
                                 {MedVar::makeConst(Constant, 8)}),
                       operation(NdOp::RETURN, 0x401006, {}, {})};
    MedToHighConverter Converter;
    Converter.setBinaryImage(&Image);
    const auto F = Converter.convert(M, Architecture);
    const ExprPtr Call = callIn(F);
    ASSERT_TRUE(Call);
    const auto Name = Named.find(Constant);
    if (Name == Named.end()) {
      EXPECT_TRUE(Call->IsIndirectCall);
      ASSERT_TRUE(Call->IndirectTarget);
      EXPECT_EQ(Call->IndirectTarget->Kind, ExprKind::Load);
      ASSERT_EQ(Call->IndirectTarget->Operands.size(), 1U);
      EXPECT_EQ(Call->IndirectTarget->Operands[0]->Kind, ExprKind::Const);
      EXPECT_EQ(Call->IndirectTarget->Operands[0]->ConstVal, Constant);
    } else {
      EXPECT_FALSE(Call->IsIndirectCall);
      EXPECT_EQ(Call->CallTarget, Name->second);
    }
  }
}

TEST(HighControlFlowSemantics, FixedImageStringArgumentIsAnAddress) {
  // `mov edi, 0x402000; call puts` in a non-PIE executable: no relocation
  // marks the immediate, but puts reads a C string there.  Only an image the
  // loader cannot move makes the number that string's address.
  const Arch Architecture = Arch::X64;
  const auto &TRI = getTargetRegInfo(Architecture);
  for (bool Fixed : {true, false}) {
    SCOPED_TRACE(Fixed);
    BinaryImage Image;
    Image.Format = BinaryFormat::ELF;
    Image.Arch = Architecture;
    Image.Bits = Bitness::Bits64;
    Image.LoadsAtLinkAddress = Fixed;
    Segment Rodata;
    Rodata.VA = 0x402000;
    Rodata.Data = {'t', 'e', 'n', 0};
    Rodata.Size = Rodata.FileSz = Rodata.Data.size();
    Rodata.Flags = SegmentFlags::Readable;
    Image.Segments.push_back(Rodata);
    MedFunc M;
    M.Entry = 0x401000;
    M.Name = "say";
    M.ReturnType = NdType::makeVoid();
    M.Blocks.resize(1);
    M.Blocks[0].Id = 0;
    M.Blocks[0].StartAddr = 0x401000;
    M.Blocks[0].EndAddr = 0x401010;
    auto Argument = machineValue(1, Architecture);
    Argument.Kind = MedVar::Reg;
    Argument.RegOff = TRI.IntParamRegs[0];
    Argument.SSAVer = 1;
    M.Blocks[0].Ops = {
        operation(NdOp::COPY, 0x401000, Argument,
                  {MedVar::makeConst(0x402000, 8)}),
        operation(NdOp::CALL, 0x401005, {}, {MedVar::makeConst(0x401100, 8)}),
        operation(NdOp::RETURN, 0x40100a, {}, {})};
    M.Blocks[0].Ops[0].Inputs[0].Provenance = ConstantAddressProvenance::Scalar;
    const std::map<va_t, std::string> Names{{0x401100, "puts"}};
    MedToHighConverter Converter;
    Converter.setBinaryImage(&Image);
    Converter.setFuncNames(&Names);
    const auto F = Converter.convert(M, Architecture);
    ExprPtr Call;
    for (const HighStmt &S : F.Body)
      if (S.Kind == StmtKind::Call && S.CallExpr)
        Call = S.CallExpr;
    ASSERT_TRUE(Call);
    ASSERT_FALSE(Call->Operands.empty());
    const HighExpr *Argument0 = Call->Operands[0].get();
    while (Argument0 && Argument0->Kind != ExprKind::Const &&
           Argument0->Operands.size() == 1)
      Argument0 = Argument0->Operands[0].get();
    ASSERT_TRUE(Argument0);
    ASSERT_EQ(Argument0->Kind, ExprKind::Const);
    EXPECT_EQ(Argument0->ConstVal, 0x402000U);
    EXPECT_EQ(Argument0->ConstProvenance,
              Fixed ? ConstantAddressProvenance::DataAddress
                    : ConstantAddressProvenance::Scalar);
  }
}

TEST(HighControlFlowSemantics, SlotReadInAnotherBlockStillNamesItsImport) {
  // `mov rsi, [__imp_Sleep]` before a loop, `call rsi` inside it: the read
  // is in another block, and the callee is still the import.
  const Arch Architecture = Arch::X64;
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Architecture;
  Image.Bits = Bitness::Bits64;
  Segment Data;
  Data.VA = 0x404000;
  Data.Size = Data.FileSz = 0x100;
  Data.Data.resize(0x100);
  Data.Flags = SegmentFlags::Readable;
  Image.Segments.push_back(Data);
  Import Sleep;
  Sleep.Name = "Sleep";
  Sleep.IATAddr = 0x404010;
  Image.Imports.push_back(Sleep);
  MedFunc M;
  M.Entry = 0x1000;
  M.Name = "spin";
  M.ReturnType = NdType::makeVoid();
  auto Target = machineValue(0, Architecture);
  Target.Kind = MedVar::Reg;
  Target.RegOff = getTargetRegInfo(Architecture).IntParamRegs[1];
  Target.SSAVer = 1;
  M.Blocks.resize(2);
  for (int I = 0; I < 2; ++I) {
    M.Blocks[I].Id = I;
    M.Blocks[I].StartAddr = 0x1000 + I * 0x10;
    M.Blocks[I].EndAddr = M.Blocks[I].StartAddr + 0x10;
  }
  M.Blocks[0].Succs = {1};
  M.Blocks[0].Ops = {
      operation(NdOp::LOAD, 0x1000, Target, {MedVar::makeConst(0x404010, 8)})};
  M.Blocks[1].Preds = {0};
  M.Blocks[1].Ops = {operation(NdOp::INDIR_CALL, 0x1010, {}, {Target}),
                     operation(NdOp::RETURN, 0x1016, {}, {})};
  MedToHighConverter Converter;
  Converter.setBinaryImage(&Image);
  const auto F = Converter.convert(M, Architecture);
  ExprPtr Call;
  std::function<void(const std::vector<HighStmt> &)> Find =
      [&](const std::vector<HighStmt> &Body) {
        for (const HighStmt &S : Body) {
          if (S.Kind == StmtKind::Call && S.CallExpr)
            Call = S.CallExpr;
          Find(S.Body);
          Find(S.ElseBody);
        }
      };
  Find(F.Body);
  ASSERT_TRUE(Call);
  EXPECT_FALSE(Call->IsIndirectCall);
  EXPECT_EQ(Call->CallTarget, "Sleep");
}

namespace {
/// An i386 cdecl function reading and rewriting its incoming stack slots.
struct I386Frame {
  MedFunc M;
  MedVar EntrySP;
  int NextId = 10;
  explicit I386Frame(int Params) {
    M.Entry = 0x1000;
    M.Name = "i386_frame";
    M.ReturnType = NdType::makeInt(4, false);
    for (int I = 0; I < Params; ++I) {
      MedVar P;
      P.Kind = MedVar::Param;
      P.Id = I;
      P.RegOff = kNoParamReg;
      P.Size = 4;
      P.TheArch = Arch::X86;
      M.Params.push_back(P);
    }
    EntrySP.Kind = MedVar::Reg;
    EntrySP.Id = 3;
    EntrySP.RegOff = getTargetRegInfo(Arch::X86).StackPointer;
    EntrySP.Size = 4;
    EntrySP.TheArch = Arch::X86;
    M.Blocks.resize(1);
    M.Blocks[0].Id = 0;
    M.Blocks[0].StartAddr = 0x1000;
    M.Blocks[0].EndAddr = 0x1040;
  }
  MedVar temp(uint16_t Size = 4) {
    MedVar T;
    T.Kind = MedVar::Temp;
    T.Id = NextId++;
    T.Size = Size;
    T.TheArch = Arch::X86;
    return T;
  }
  /// The address of the incoming stack slot at entry offset \p Offset.
  MedVar slot(va_t Address, int64_t Offset) {
    const MedVar Address32 = temp();
    M.Blocks[0].Ops.push_back(
        operation(NdOp::INT_ADD, Address, Address32,
                  {EntrySP, MedVar::makeConst(uint64_t(Offset), 4)}));
    return Address32;
  }
  MedVar returnRegister(int Version) const {
    MedVar R;
    R.Kind = MedVar::Reg;
    R.Id = 6;
    R.RegOff = getTargetRegInfo(Arch::X86).IntReturnReg;
    R.Size = 4;
    R.SSAVer = Version;
    R.TheArch = Arch::X86;
    return R;
  }
};

ExprPtr firstCall(const std::vector<HighStmt> &Body) {
  for (const HighStmt &S : Body) {
    if (S.Kind == StmtKind::Call && S.CallExpr)
      return S.CallExpr;
    if ((S.Kind == StmtKind::Assign || S.Kind == StmtKind::Return) && S.Val &&
        S.Val->Kind == ExprKind::Call)
      return S.Val;
    if (S.Kind == StmtKind::Return && S.RetVal) {
      const HighExpr *E = S.RetVal.get();
      while (E && E->Kind != ExprKind::Call && E->Operands.size() == 1)
        E = E->Operands[0].get();
      if (E && E->Kind == ExprKind::Call)
        return std::make_shared<HighExpr>(*E);
    }
  }
  return nullptr;
}

bool readsStack(const HighExpr &E) {
  if (E.Kind == ExprKind::Var && E.Var.Kind == MedVar::Reg &&
      E.Var.RegOff == getTargetRegInfo(Arch::X86).StackPointer)
    return true;
  for (const ExprPtr &Operand : E.Operands)
    if (Operand && readsStack(*Operand))
      return true;
  return false;
}
} // namespace

TEST(HighControlFlowSemantics, WrittenStackArgumentStartsAsTheArgument) {
  // `addl $1, 4(%esp)` keeps arg0's home a memory slot: the function writes
  // it. Its first read must see the argument, not an uninitialized local.
  I386Frame Frame(1);
  Frame.M.MutableStackParamHomes = {{0, 4}};
  const MedVar Slot = Frame.slot(0x1000, 4);
  const MedVar Old = Frame.temp(), New = Frame.temp(), Final = Frame.temp();
  auto &Ops = Frame.M.Blocks[0].Ops;
  Ops.push_back(operation(NdOp::LOAD, 0x1000, Old, {Slot}));
  Ops.push_back(
      operation(NdOp::INT_ADD, 0x1000, New, {Old, MedVar::makeConst(1, 4)}));
  Ops.push_back(operation(NdOp::STORE, 0x1000, {}, {Slot, New}));
  Ops.push_back(operation(NdOp::LOAD, 0x1008, Final, {Slot}));
  const MedVar Result = Frame.returnRegister(1);
  Ops.push_back(operation(NdOp::COPY, 0x1008, Result, {Final}));
  Ops.push_back(operation(NdOp::RETURN, 0x100c, {}, {Result}));
  const auto F = MedToHighConverter().convert(Frame.M, Arch::X86);
  EXPECT_NO_THROW(EXPECT_EQ(execute(F, 41), 42U));
}

TEST(HighControlFlowSemantics, TailJumpPassesTheRewrittenIncomingSlots) {
  // `int swapper(int a, int b) { return callee(b, a); }` at -O2 swaps its
  // own incoming slots and jumps: the callee reads 4(%esp) then 8(%esp).
  I386Frame Frame(2);
  Frame.M.MutableStackParamHomes = {{0, 4}, {1, 8}};
  const MedVar High = Frame.slot(0x1000, 8);
  const MedVar B = Frame.temp();
  auto &Ops = Frame.M.Blocks[0].Ops;
  Ops.push_back(operation(NdOp::LOAD, 0x1000, B, {High}));
  const MedVar Low = Frame.slot(0x1004, 4);
  const MedVar A = Frame.temp();
  Ops.push_back(operation(NdOp::LOAD, 0x1004, A, {Low}));
  Ops.push_back(operation(NdOp::STORE, 0x1008, {}, {Low, B}));
  Ops.push_back(operation(NdOp::STORE, 0x100c, {}, {High, A}));
  const MedVar Result = Frame.returnRegister(1);
  Ops.push_back(
      operation(NdOp::CALL, 0x1010, Result, {MedVar::makeConst(0x2000, 4)}));
  Ops.push_back(operation(NdOp::RETURN, 0x1010, {}, {Result}));
  const std::map<va_t, std::string> Names{{0x2000, "callee"}};
  MedToHighConverter Converter;
  Converter.setFuncNames(&Names);
  const auto F = Converter.convert(Frame.M, Arch::X86);
  const ExprPtr Call = firstCall(F.Body);
  ASSERT_TRUE(Call);
  ASSERT_EQ(Call->Operands.size(), 2U);
  ASSERT_EQ(Call->Operands[0]->Kind, ExprKind::Var);
  ASSERT_EQ(Call->Operands[1]->Kind, ExprKind::Var);
  EXPECT_EQ(Call->Operands[0]->Var.Id, B.Id);
  EXPECT_EQ(Call->Operands[1]->Var.Id, A.Id);
}

TEST(HighControlFlowSemantics, CallTargetKeepsTheValueReadBeforeAStore) {
  // `return fns[i % 3](x);` reads i from 4(%esp), stores x there for the
  // tail call, then jumps through `fns(,%ecx,4)`. The target must use the
  // i read before the store, not reread the slot.
  I386Frame Frame(2);
  Frame.M.MutableStackParamHomes = {{0, 4}};
  const MedVar Low = Frame.slot(0x1000, 4);
  const MedVar I = Frame.temp(), Index = Frame.temp(), Offset = Frame.temp(),
               Entry = Frame.temp(), Target = Frame.temp();
  auto &Ops = Frame.M.Blocks[0].Ops;
  Ops.push_back(operation(NdOp::LOAD, 0x1000, I, {Low}));
  Ops.push_back(
      operation(NdOp::INT_AND, 0x1004, Index, {I, MedVar::makeConst(3, 4)}));
  Ops.push_back(operation(NdOp::STORE, 0x1008, {}, {Low, Frame.M.Params[1]}));
  Ops.push_back(operation(NdOp::INT_MULT, 0x100c, Offset,
                          {Index, MedVar::makeConst(4, 4)}));
  Ops.push_back(operation(NdOp::INT_ADD, 0x100c, Entry,
                          {Offset, MedVar::makeConst(0x804c040, 4)}));
  Ops.push_back(operation(NdOp::LOAD, 0x100c, Target, {Entry}));
  const MedVar Result = Frame.returnRegister(1);
  Ops.push_back(operation(NdOp::INDIR_CALL, 0x100c, Result, {Target}));
  Ops.push_back(operation(NdOp::RETURN, 0x100c, {}, {Result}));
  const auto F = MedToHighConverter().convert(Frame.M, Arch::X86);
  const ExprPtr Call = firstCall(F.Body);
  ASSERT_TRUE(Call);
  ASSERT_TRUE(Call->IndirectTarget);
  EXPECT_FALSE(readsStack(*Call->IndirectTarget))
      << Call->IndirectTarget->str();
}

MedFunc loopFunction(Arch Architecture, bool Swap, bool ReversePhis) {
  MedFunc F;
  F.Entry = 0x1000;
  F.Name = "phi_edge_snapshot";
  F.ReturnType = NdType::makeInt(8, false);
  auto Count = machineValue(0, Architecture);
  Count.Kind = MedVar::Param;
  Count.RegOff = getTargetRegInfo(Architecture).IntParamRegs[0];
  F.Params = {Count};
  auto A = machineValue(1, Architecture), B = machineValue(2, Architecture);
  auto N = machineValue(3, Architecture), Next = machineValue(4, Architecture);
  auto NextN = machineValue(5, Architecture),
       Condition = machineValue(6, Architecture);
  auto Combined = machineValue(7, Architecture),
       Return = machineValue(8, Architecture);
  Return.Kind = MedVar::Reg;
  Return.RegOff = getTargetRegInfo(Architecture).IntReturnReg;
  F.Blocks.resize(3);
  for (int I = 0; I < 3; ++I) {
    F.Blocks[I].Id = I;
    F.Blocks[I].StartAddr = 0x1000 + I * 0x100;
    F.Blocks[I].EndAddr = F.Blocks[I].StartAddr + 0x40;
  }
  auto &Entry = F.Blocks[0];
  Entry.Succs = {1};
  Entry.Ops = {
      operation(NdOp::BRANCH, 0x1000, {}, {MedVar::makeConst(0x1100, 8)})};
  auto &Loop = F.Blocks[1];
  Loop.Preds = {0, 1};
  Loop.Succs = {2, 1};
  Loop.Phis = {{A, {{0, MedVar::makeConst(1, 8)}, {1, Swap ? B : Next}}},
               {B, {{0, MedVar::makeConst(2, 8)}, {1, A}}},
               {N, {{0, Count}, {1, NextN}}}};
  if (ReversePhis)
    std::reverse(Loop.Phis.begin(), Loop.Phis.end());
  if (!Swap)
    Loop.Ops.push_back(
        operation(NdOp::INT_ADD, 0x1100, Next, {A, MedVar::makeConst(2, 8)}));
  Loop.Ops.push_back(
      operation(NdOp::INT_SUB, 0x1104, NextN, {N, MedVar::makeConst(1, 8)}));
  Condition.Size = 1;
  Loop.Ops.push_back(operation(NdOp::INT_NOTEQUAL, 0x1108, Condition,
                               {NextN, MedVar::makeConst(0, 8)}));
  Loop.Ops.push_back(operation(NdOp::COND_BR, 0x110c, {},
                               {MedVar::makeConst(0x1100, 8), Condition}));
  auto &Exit = F.Blocks[2];
  Exit.Preds = {1};
  if (Swap) {
    Exit.Ops.push_back(operation(NdOp::INT_MULT, 0x1200, Combined,
                                 {A, MedVar::makeConst(100, 8)}));
    Exit.Ops.push_back(operation(NdOp::INT_ADD, 0x1204, Return, {Combined, B}));
  } else {
    Exit.Ops.push_back(operation(NdOp::COPY, 0x1200, Return, {Next}));
  }
  Exit.Ops.push_back(operation(NdOp::RETURN, 0x1208, {}, {Return}));
  return F;
}

TEST(HighControlFlowSemantics, ParallelPhiCyclesRunOnlyOnTheirTakenEdge) {
  for (auto Architecture : {Arch::AArch64, Arch::X64})
    for (bool Reverse : {false, true}) {
      auto F = MedToHighConverter().convert(
          loopFunction(Architecture, true, Reverse), Architecture);
      for (unsigned Count = 1; Count <= 8; ++Count) {
        SCOPED_TRACE(Count);
        EXPECT_EQ(execute(F, Count), Count % 2 ? 102u : 201u);
      }
    }
}

TEST(HighControlFlowSemantics, BranchAndIndependentSlotTakeTheirOwnPhiEdges) {
  constexpr Arch A = Arch::MIPS64EL;
  MedFunc M;
  M.Name = "independent_slot";
  M.Entry = 0x1000;
  M.ReturnType = NdType::makeInt(8, false);
  auto Input = machineValue(0, A);
  Input.Kind = MedVar::Param;
  Input.RegOff = getTargetRegInfo(A).IntParamRegs[0];
  M.Params = {Input};
  for (va_t Start : {0x1000, 0x1010, 0x1020, 0x1100, 0x1104}) {
    auto &B = M.Blocks.emplace_back();
    B.Id = static_cast<int>(M.Blocks.size()) - 1;
    B.StartAddr = Start;
    B.EndAddr = Start + 8;
  }
  const auto C = [](uint64_t Value) { return MedVar::makeConst(Value, 8); };
  auto Seed = machineValue(1, A), Direct = machineValue(2, A);
  Seed.Size = Direct.Size = 1;
  auto &Entry = M.Blocks[0], &Setup = M.Blocks[1], &Select = M.Blocks[2];
  Entry.Succs = {1, 2};
  Entry.Ops = {operation(NdOp::INT_EQUAL, 0x1000, Seed, {Input, C(2)}),
               operation(NdOp::COND_BR, 0x1004, {}, {C(0x1010), Seed})};
  Setup.Preds = {0};
  Setup.Succs = {3};
  Setup.Ops = {operation(NdOp::BRANCH, 0x1010, {}, {C(0x1100)})};
  Select.Preds = {0};
  Select.Succs = {3, 4};
  Select.Ops = {operation(NdOp::INT_EQUAL, 0x1020, Direct, {Input, C(0)}),
                operation(NdOp::COND_BR, 0x1024, {}, {C(0x1104), Direct})};

  // The jump executes the addition at 0x1104 and lands on it again. A
  // direct jump from Select enters after the jump's outgoing PHI copies.
  auto &Jump = M.Blocks[3], &Slot = M.Blocks[4];
  auto Base = machineValue(3, A), Added = machineValue(4, A);
  auto Incoming = machineValue(5, A), Result = machineValue(6, A);
  Result.Kind = MedVar::Reg;
  Result.RegOff = getTargetRegInfo(A).IntReturnReg;
  Jump.Preds = {1, 2};
  Jump.Succs = {4};
  Jump.Phis = {{Base, {{1, C(40)}, {2, C(3)}}}};
  Jump.Ops = {operation(NdOp::INT_ADD, 0x1104, Added, {Base, C(7)}),
              operation(NdOp::BRANCH, 0x1100, {}, {C(0x1104)})};
  Slot.Preds = {2, 3};
  Slot.Phis = {{Incoming, {{2, C(100)}, {3, Added}}}};
  Slot.Ops = {operation(NdOp::INT_ADD, 0x1104, Result, {Incoming, C(7)}),
              operation(NdOp::RETURN, 0x1108, {}, {Result})};
  for (int Order = 0; Order < 2; ++Order) {
    const HighFunc F = MedToHighConverter().convert(M, A);
    EXPECT_EQ(execute(F, 0, true), 107u);
    EXPECT_EQ(execute(F, 1, true), 17u);
    EXPECT_EQ(execute(F, 2, true), 54u);
    std::reverse(Select.Succs.begin(), Select.Succs.end());
  }
}

TEST(HighControlFlowSemantics, ConditionalLatchPreservesExitPhiAndBypass) {
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    auto Med = loopFunction(Architecture, false, false);
    auto Condition = machineValue(10, Architecture);
    Condition.Size = 1;
    auto Output = machineValue(11, Architecture);
    auto &Entry = Med.Blocks[0];
    Entry.Succs = {1, 2};
    Entry.Ops = {operation(NdOp::INT_EQUAL, 0x1000, Condition,
                           {Med.Params[0], MedVar::makeConst(0, 8)}),
                 operation(NdOp::COND_BR, 0x1004, {},
                           {MedVar::makeConst(0x1200, 8), Condition})};
    auto &Exit = Med.Blocks[2];
    Exit.Preds = {0, 1};
    Exit.Phis = {
        {Output,
         {{0, MedVar::makeConst(99, 8)}, {1, machineValue(4, Architecture)}}}};
    Exit.Ops[0].Inputs[0] = Output;
    auto Function = MedToHighConverter().convert(Med, Architecture);
    walkStmts(Function.Body, [&](const HighStmt &Statement) {
      if (Statement.Kind == StmtKind::Goto)
        EXPECT_NE(Statement.GotoTarget, 0U);
    });
    for (unsigned Count = 0; Count != 9; ++Count)
      EXPECT_EQ(execute(Function, Count), Count ? 2 * Count + 1 : 99);
  }
}

TEST(HighControlFlowSemantics, LoopExpressionKeepsItsPrePhiSnapshot) {
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    auto F = MedToHighConverter().convert(
        loopFunction(Architecture, false, false), Architecture);
    for (unsigned Count = 1; Count <= 8; ++Count) {
      SCOPED_TRACE(Count);
      EXPECT_EQ(execute(F, Count), 1 + Count * 2);
    }
  }
}
TEST(HighControlFlowSemantics, SingleUseExpressionRetainsItsPhiSnapshot) {
  HighFunc F;
  auto First = assign(0x1000, 1, 10);
  First.IsPhiCopy = true;
  auto Snapshot = assign(0x1004, 2, 0);
  Snapshot.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(7, 8));
  auto Overwrite = assign(0x1008, 1, 20);
  Overwrite.IsPhiCopy = true;
  F.Body = {First, Snapshot, Overwrite, result(0x100c, local(2))};
  ASSERT_EQ(execute(F, 0), 17u);
  inlineSingleDefSingleUse(F.Body);
  EXPECT_EQ(execute(F, 0), 17u);
}

TEST(HighControlFlowSemantics, ImmutableSingleUseExpressionStillInlines) {
  HighFunc F;
  auto Calculation = assign(0x1004, 2, 0);
  Calculation.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(7, 8));
  F.Body = {assign(0x1000, 1, 10), Calculation, result(0x1008, local(2))};
  inlineSingleDefSingleUse(F.Body);
  EXPECT_EQ(execute(F, 0), 17u);
  EXPECT_EQ(F.Body.back().RetVal->Kind, ExprKind::BinOp);
}

TEST(HighControlFlowSemantics, CopyStabilityFollowsEverySharedDefinition) {
  auto Seed = assign(0x1000, 1, 7);
  Seed.IsPhiCopy = true;
  ExprPtr Shared = local(1);
  for (unsigned I = 0; I < 128; ++I)
    Shared = HighExpr::makeBinop(NdOp::INT_ADD, Shared, Shared);
  std::vector<HighStmt> Body{Seed};
  VarKeyMap<ExprPtr> Candidates;
  for (unsigned I = 2; I < 1024; ++I) {
    auto S = assign(0x1000 + 4 * I, I, 0);
    S.Val = Shared;
    Candidates[varKey(S.Dst->Var)] = S.Val;
    Body.push_back(std::move(S));
  }
  // A parameter that prints with the same numeric id is a different input.
  auto Parameter = local(1);
  Parameter->Var.Kind = MedVar::Param;
  auto Stable = assign(0x3000, 2048, 0);
  Stable.Val = Parameter;
  Candidates[varKey(Stable.Dst->Var)] = Parameter;
  Body.push_back(Stable);

  filterStableCopyCandidates(Body, Candidates);

  ASSERT_EQ(Candidates.size(), 1u);
  EXPECT_EQ(Candidates.at(varKey(Stable.Dst->Var)), Parameter);
  EXPECT_EQ(Body[1].Val, Shared);
}

TEST(HighControlFlowSemantics, CopyStabilityKeepsTheAddressOfALocal) {
  auto Input = assign(0x1000, 1, 7);
  auto Saved = assign(0x1004, 2, 0);
  Saved.Val = local(1);
  auto Address = std::make_shared<HighExpr>();
  Address->Kind = ExprKind::Addr;
  Address->Operands = {local(1)};
  HighStmt Write;
  Write.Kind = StmtKind::Call;
  Write.CallExpr = HighExpr::makeCall("update", 0x2000, {Address});
  std::vector<HighStmt> Body{Input, Saved, Write, result(0x100c, local(2))};
  VarKeyMap<ExprPtr> Candidates = {{varKey(Input.Dst->Var), Input.Val},
                                   {varKey(Saved.Dst->Var), Saved.Val}};

  // The call takes &input and may overwrite it. Saved still holds 7.
  EXPECT_FALSE(inlineSingleDefs(Body, Candidates));
  EXPECT_EQ(Address->Operands[0]->Kind, ExprKind::Var);
  EXPECT_EQ(Body.back().RetVal->Var.Id, 2);
}

TEST(HighControlFlowSemantics, CopyStabilityFollowsAdditionalWrites) {
  auto Input = assign(0x1000, 1, 7);
  auto Saved = assign(0x1004, 2, 0);
  Saved.Val = local(1);
  auto Independent = assign(0x1008, 3, 8);
  auto Check = [&](HighStmt Write) {
    VarKeyMap<ExprPtr> Candidates = {
        {varKey(Input.Dst->Var), Input.Val},
        {varKey(Saved.Dst->Var), Saved.Val},
        {varKey(Independent.Dst->Var), Independent.Val}};
    filterStableCopyCandidates({Input, Saved, Independent, Write}, Candidates);
    EXPECT_EQ(Candidates.size(), 1u);
    EXPECT_TRUE(Candidates.count(varKey(Independent.Dst->Var)));
  };

  auto Edge = assign(0x100c, 1, 9);
  Edge.Dst->Kind = ExprKind::Phi;
  Check(Edge);

  HighStmt Update;
  Update.Kind = StmtKind::Call;
  Update.CallExpr = HighExpr::makeCall("produce", 0x2000, {});
  Update.CallExpr->IntrinsicOutputs = {Input.Dst->Var};
  Check(Update);

  auto Expression = assign(0x100c, 4, 0);
  Expression.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, Update.CallExpr, local(3));
  Check(Expression);
}

TEST(HighControlFlowSemantics, AddressedLocalIsNotTheStorageItReads) {
  auto Read = assign(0x1000, 2, 0);
  Read.Val = HighExpr::makeLoad(local(9), Read.Dst->Type);
  auto Address = std::make_shared<HighExpr>();
  Address->Kind = ExprKind::Addr;
  Address->Operands = {local(2)};
  HighStmt Observe;
  Observe.Kind = StmtKind::Call;
  Observe.CallExpr = HighExpr::makeCall("observe", 0x2000, {Address});
  HighFunc F;
  F.Body = {Read, Observe};
  // observe(&copy) may modify copy. It must never become observe(&*source).
  EXPECT_FALSE(inlineAdjacentLoads(F));
  EXPECT_EQ(F.Body.size(), 2u);
  EXPECT_EQ(Address->Operands[0]->Kind, ExprKind::Var);

  Observe.CallExpr->Operands = {local(2)};
  F.Body = {Read, Observe};
  ASSERT_TRUE(inlineAdjacentLoads(F));
  EXPECT_EQ(Observe.CallExpr->Operands[0], Read.Val);
}

TEST(HighControlFlowSemantics, AddressedLocalKeepsTheTimeOfACopy) {
  auto Address = std::make_shared<HighExpr>();
  Address->Kind = ExprKind::Addr;
  Address->Operands = {local(1)};
  HighStmt Remember;
  Remember.Kind = StmtKind::Call;
  Remember.CallExpr = HighExpr::makeCall("remember", 0x2000, {Address});
  auto Value = assign(0x1004, 2, 7);
  HighStmt Inspect;
  Inspect.Kind = StmtKind::Call;
  Inspect.CallExpr = HighExpr::makeCall("inspect", 0x3000, {});
  auto Copy = assign(0x100c, 1, 0);
  Copy.Val = local(2);
  HighFunc F;
  // inspect() may read the earlier value at the remembered address.
  F.Body = {Remember, Value, Inspect, Copy};
  EXPECT_FALSE(foldCopiesIntoDefinitions(F));
  EXPECT_EQ(F.Body.size(), 4u);
  EXPECT_EQ(F.Body[1].Dst->Var.Id, 2);

  F.Body = {Value, Inspect, Copy};
  ASSERT_TRUE(foldCopiesIntoDefinitions(F));
  EXPECT_EQ(F.Body.size(), 2u);
  EXPECT_EQ(F.Body[0].Dst->Var.Id, 1);
}

TEST(HighControlFlowSemantics, CopyStabilityPropagatesALateSelfRead) {
  auto Dependent = assign(0x1000, 1, 0);
  Dependent.Val = local(2);
  auto Self = assign(0x1004, 2, 0);
  Self.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(2), HighExpr::makeConst(1, 8));
  auto Stable = assign(0x1008, 3, 4);
  VarKeyMap<ExprPtr> Candidates = {{varKey(Dependent.Dst->Var), Dependent.Val},
                                   {varKey(Self.Dst->Var), Self.Val},
                                   {varKey(Stable.Dst->Var), Stable.Val},
                                   {varKey(local(9)->Var), Stable.Val}};
  filterStableCopyCandidates({Dependent, Self, Stable}, Candidates);
  ASSERT_EQ(Candidates.size(), 1u);
  EXPECT_EQ(Candidates.at(varKey(Stable.Dst->Var)), Stable.Val);

  // The proposed replacement may already have resolved a copy chain and
  // differ from the assignment's immediate RHS. It needs its own proof.
  Candidates = {{varKey(Stable.Dst->Var), Dependent.Val}};
  filterStableCopyCandidates({Dependent, Self, Stable}, Candidates);
  EXPECT_TRUE(Candidates.empty());

  Self.Val = local(2);
  Candidates = {{varKey(Dependent.Dst->Var), Dependent.Val},
                {varKey(Self.Dst->Var), Self.Val}};
  filterStableCopyCandidates({Dependent, Self, Stable}, Candidates);
  EXPECT_TRUE(Candidates.empty());
}

TEST(HighControlFlowSemantics, CopyStabilityDistinguishesLocalAndSharedCycles) {
  auto First = assign(0x1000, 1, 0);
  auto Second = assign(0x1004, 2, 0);
  First.Val = local(2);
  Second.Val = local(1);
  VarKeyMap<ExprPtr> Candidates = {{varKey(First.Dst->Var), First.Val},
                                   {varKey(Second.Dst->Var), Second.Val}};
  filterStableCopyCandidates({First, Second}, Candidates);
  // A cycle between distinct definitions does not assert either RHS reads
  // its own destination. Copy-chain resolution separately keeps such cycles.
  EXPECT_EQ(Candidates.size(), 2u);
  Second.IsPhiCopy = true;
  filterStableCopyCandidates({First, Second}, Candidates);
  EXPECT_TRUE(Candidates.empty());

  auto A = HighExpr::makeUnary(NdOp::INT_NEG2, HighExpr::makeConst(0, 8));
  auto B = HighExpr::makeBinop(NdOp::INT_ADD, A, local(2));
  A->Operands = {B};
  First.Val = A;
  Candidates = {{varKey(First.Dst->Var), B}};
  filterStableCopyCandidates({First, Second}, Candidates);
  A->Operands.clear(); // Release the deliberately cyclic fixture.
  EXPECT_TRUE(Candidates.empty());
}

TEST(HighControlFlowSemantics, CopyStabilityRechecksAfterSharedMutation) {
  auto Input = assign(0x1000, 1, 10);
  auto Value = assign(0x1004, 2, 0);
  Value.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(7, 8));
  const auto Original = Value.Val;
  VarKeyMap<ExprPtr> Candidates = {{varKey(Value.Dst->Var), Value.Val}};
  filterStableCopyCandidates({Input, Value}, Candidates);
  ASSERT_EQ(Candidates.size(), 1u);

  Input.IsPhiCopy = true;
  filterStableCopyCandidates({Input, Value}, Candidates);
  EXPECT_TRUE(Candidates.empty());
  Input.IsPhiCopy = false;
  Value.Val->Operands[0] = local(2);
  Candidates = {{varKey(Value.Dst->Var), Original}};
  filterStableCopyCandidates({Input, Value}, Candidates);
  EXPECT_TRUE(Candidates.empty());

  Value.Val->Operands[0] = local(1);
  Candidates = {{varKey(Value.Dst->Var), Original}};
  filterStableCopyCandidates({Input, Value}, Candidates);
  ASSERT_EQ(Candidates.size(), 1u);
  EXPECT_EQ(Candidates.at(varKey(Value.Dst->Var)), Original);
}

TEST(HighControlFlowSemantics, SharedExpressionKeepsItsRepeatedInputUse) {
  HighFunc F;
  auto Calculation = assign(0x1004, 2, 0);
  Calculation.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(7, 8));
  auto Shared =
      HighExpr::makeBinop(NdOp::INT_ADD, local(2), HighExpr::makeConst(1, 8));
  auto FirstUse = assign(0x1008, 3, 0);
  FirstUse.Val = Shared;
  auto SecondUse = assign(0x100c, 4, 0);
  SecondUse.Val = Shared;
  F.Body = {
      assign(0x1000, 1, 10), Calculation, FirstUse, SecondUse,
      result(0x1010, HighExpr::makeBinop(NdOp::INT_ADD, local(3), local(4)))};
  ASSERT_EQ(execute(F, 0), 36u);
  inlineSingleDefSingleUse(F.Body);
  EXPECT_EQ(execute(F, 0), 36u);
  EXPECT_EQ(Shared->Operands[0]->Kind, ExprKind::Var);
  EXPECT_EQ(Shared->Operands[0]->Var.Id, 2u);
}

TEST(HighControlFlowSemantics, MultiUseCopiesClassifySitesBeforeSharedNodes) {
  for (bool Share : {false, true}) {
    SCOPED_TRACE(Share);
    auto First = assign(0x1004, 2, 0);
    auto Second = assign(0x1008, 3, 0);
    First.Val = local(1);
    Second.Val = Share ? First.Val : local(1);
    auto Sum = HighExpr::makeBinop(NdOp::INT_ADD, local(2), local(3));
    HighFunc F;
    F.Body = {assign(0x1000, 1, 7), First, Second, result(0x100c, Sum)};
    ASSERT_EQ(execute(F, 0), 14u);

    foldMultiUseCopies(F.Body);

    EXPECT_EQ(F.Body[1].Val, F.Body[0].Val);
    EXPECT_EQ(F.Body[2].Val, F.Body[0].Val);
    EXPECT_EQ(execute(F, 0), 14u);
  }
}

TEST(HighControlFlowSemantics, MultiUseCopiesKeepOtherReadsOfTheSameLocal) {
  auto First = assign(0x1004, 2, 0);
  First.Val = local(1);
  auto Second = assign(0x1008, 3, 0);
  Second.Val = First.Val;
  auto Source = assign(0x1000, 1, 7);
  auto Sum = HighExpr::makeBinop(NdOp::INT_ADD, First.Val, local(2));
  HighFunc F;
  F.Body = {Source, First, result(0x1008, Sum)};
  foldMultiUseCopies(F.Body);
  EXPECT_EQ(F.Body[1].Val, First.Val);
  EXPECT_EQ(execute(F, 0), 14u);

  // Two copies that share a leaf and a distinct target read used to
  // look like two copies and two reads in total.
  auto Call = HighExpr::makeCall("", 0, {});
  Call->IsIndirectCall = true;
  Call->IndirectTarget = local(1);
  F.Body = {Source, First, Second, result(0x100c, Call)};
  foldMultiUseCopies(F.Body);
  EXPECT_EQ(F.Body[1].Val, First.Val);
  EXPECT_EQ(F.Body[2].Val, Second.Val);

  auto Store = assign(0x1008, 4, 42);
  Store.Dst = HighExpr::makeLoad(First.Val, NdType::makeInt(8));
  F.Body = {Source, First, Store};
  foldMultiUseCopies(F.Body);
  EXPECT_EQ(F.Body[1].Val, First.Val);
}

TEST(HighControlFlowSemantics, CopyChainKeepsItsSharedSourceDefinition) {
  HighFunc F;
  auto Shared = local(1);
  auto Copy = assign(0x1004, 2, 0);
  Copy.Val = Shared;
  F.Body = {
      assign(0x1000, 1, 7), Copy,
      result(0x1008, HighExpr::makeBinop(NdOp::INT_ADD, Shared, local(2)))};
  ASSERT_EQ(execute(F, 0), 14u);
  const auto Before = analyzeHighSourceFlow(F, true);
  ASSERT_TRUE(Before.Complete);
  ASSERT_TRUE(Before.Items.empty());

  // Sharing an expression object does not merge its two source use sites.
  foldCopyChains(F);

  const auto After = analyzeHighSourceFlow(F, true);
  EXPECT_TRUE(After.Complete);
  EXPECT_TRUE(After.Items.empty());
  EXPECT_EQ(execute(F, 0), 14u);
}

TEST(HighControlFlowSemantics, CopyChainKeepsDependenciesOfParallelRewrites) {
  HighFunc F;
  auto FirstCopy = assign(0x1004, 2, 0);
  FirstCopy.Val = local(1);
  auto SecondCopy = assign(0x1008, 3, 0);
  SecondCopy.Val = local(2);
  F.Body = {assign(0x1000, 1, 7), FirstCopy, SecondCopy,
            result(0x100c, local(3))};
  ASSERT_EQ(execute(F, 0), 7u);

  foldCopyChains(F);

  // Rewriting the second copy can still depend on the first copy's source.
  for (bool CleanDeadValues : {false, true}) {
    SCOPED_TRACE(CleanDeadValues);
    if (CleanDeadValues)
      eliminateUnusedValues(F.Body);
    const auto Flow = analyzeHighSourceFlow(F, true);
    EXPECT_TRUE(Flow.Complete);
    EXPECT_TRUE(Flow.Items.empty());
    EXPECT_EQ(execute(F, 0), 7u);
  }
}

TEST(HighControlFlowSemantics, CopyChainCountsUsesInEverySwitchArm) {
  for (bool InDefault : {false, true}) {
    SCOPED_TRACE(InDefault);
    HighFunc F;
    auto Copy = assign(0x1004, 2, 0);
    Copy.Val = local(1);
    auto Sum = HighExpr::makeBinop(NdOp::INT_ADD, local(1), local(2));
    HighStmt Dispatch;
    Dispatch.Kind = StmtKind::Switch;
    Dispatch.Addr = 0x1008;
    MedVar Selector;
    Selector.Kind = MedVar::Param;
    Selector.Size = 8;
    Dispatch.SwitchExpr = HighExpr::makeVar(Selector);
    Dispatch.Cases.push_back({0, {result(0x100c, InDefault ? local(2) : Sum)}});
    Dispatch.DefaultBody = {result(0x1010, InDefault ? Sum : local(2))};
    F.Body = {assign(0x1000, 1, 7), Copy, Dispatch};
    for (uint64_t Selector : {0, 1})
      ASSERT_EQ(execute(F, Selector), bool(Selector) == InDefault ? 14u : 7u);

    foldCopyChains(F);
    eliminateUnusedValues(F.Body);

    const auto Flow = analyzeHighSourceFlow(F, true);
    EXPECT_TRUE(Flow.Complete);
    EXPECT_TRUE(Flow.Items.empty());
    for (uint64_t Selector : {0, 1})
      EXPECT_EQ(execute(F, Selector), bool(Selector) == InDefault ? 14u : 7u);
  }
}

TEST(HighControlFlowSemantics, CopyChainRetainsItsSourceBranchEntry) {
  HighFunc F;
  auto Copy = assign(0x1008, 2, 0);
  Copy.Val = local(1);
  F.Body = {jump(0x1000, 0x1004), assign(0x1004, 1, 7), Copy,
            result(0x100c, local(2))};
  ASSERT_EQ(execute(F, 0, true), 7u);

  foldCopyChains(F);

  for (bool CleanDeadValues : {false, true}) {
    SCOPED_TRACE(CleanDeadValues);
    if (CleanDeadValues)
      eliminateUnusedValues(F.Body);
    const auto Flow = analyzeHighSourceFlow(F, true);
    EXPECT_TRUE(Flow.Complete);
    EXPECT_TRUE(Flow.Items.empty());
    EXPECT_EQ(execute(F, 0, true), 7u);
  }
}

TEST(HighControlFlowSemantics, SharedOperandsKeepDistinctUsesInLateCopies) {
  // Each additional node doubles the paths to its child without adding
  // another definition. Only a single read may take the original load.
  const auto Shared = [](ExprPtr E) {
    for (unsigned I = 0; I < 40; ++I)
      E = HighExpr::makeBinop(NdOp::INT_ADD, E, E);
    return E;
  };
  HighStmt Read = assign(0x1000, 2, 0);
  Read.Val = HighExpr::makeLoad(local(9), Read.Dst->Type);
  HighFunc F;
  F.Body = {Read, result(0x1004, Shared(local(2)))};
  EXPECT_FALSE(inlineAdjacentLoads(F));
  ASSERT_EQ(F.Body.size(), 2u);

  const auto Other = Shared(local(3));
  F.Body = {Read, result(0x1004,
                         HighExpr::makeBinop(NdOp::INT_ADD, Other, local(2)))};
  ASSERT_TRUE(inlineAdjacentLoads(F));
  ASSERT_EQ(F.Body.size(), 1u);
  EXPECT_EQ(F.Body.front().RetVal->Operands.front(), Other);
  EXPECT_EQ(F.Body.front().RetVal->Operands.back(), Read.Val);

  HighStmt Between = assign(0x1004, 4, 0);
  Between.Val = Other;
  HighStmt Copy = assign(0x1008, 1, 0);
  Copy.Val = local(2);
  F.Body = {Read, Between, Copy, result(0x100c, local(1))};
  ASSERT_TRUE(foldCopiesIntoDefinitions(F));
  EXPECT_EQ(F.Body.front().Dst, Copy.Dst);
  Between.Val = Shared(local(1));
  F.Body = {Read, Between, Copy, result(0x100c, local(1))};
  EXPECT_FALSE(foldCopiesIntoDefinitions(F));
}

TEST(HighControlFlowSemantics, AdjacentLoadRequiresUnconditionalUse) {
  auto Local = [](unsigned Id, unsigned Bytes) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.Id = Id;
    V.Size = Bytes;
    return HighExpr::makeVar(V, NdType::makeInt(Bytes, false));
  };
  for (NdOp Op : {NdOp::SELECT, NdOp::BOOL_AND, NdOp::BOOL_OR}) {
    SCOPED_TRACE(static_cast<int>(Op));
    for (bool First : {false, true}) {
      const auto Captured = Local(1, 1);
      const auto Condition = Local(2, 1);
      auto Expr = HighExpr::makeBinop(Op, First ? Captured : Condition,
                                      First ? Condition : Captured);
      if (Op == NdOp::SELECT)
        Expr->Operands.push_back(HighExpr::makeConst(0, 1));
      Expr->Type = Captured->Type;
      HighStmt Capture;
      Capture.Kind = StmtKind::Assign;
      Capture.Dst = Captured;
      Capture.Val = HighExpr::makeLoad(Local(3, 8), Captured->Type);
      HighFunc F;
      F.Body = {Capture, result(0x1010, Expr)};
      EXPECT_EQ(inlineAdjacentLoads(F), First);
      EXPECT_EQ(F.Body.size(), First ? 1u : 2u);
    }
  }

  // The target of an indirect call is evaluated as well as its arguments.
  auto Captured = Local(4, 8);
  auto Call = HighExpr::makeCall("", 0, {Captured});
  Call->IsIndirectCall = true;
  Call->IndirectTarget = HighExpr::makeCall("replace_target", 0x2000, {});
  HighStmt Capture;
  Capture.Kind = StmtKind::Assign;
  Capture.Dst = Captured;
  Capture.Val = HighExpr::makeLoad(Local(5, 8), Captured->Type);
  HighFunc F;
  F.Body = {Capture, result(0x1020, Call)};
  EXPECT_FALSE(inlineAdjacentLoads(F));
  EXPECT_EQ(F.Body.size(), 2u);
}

TEST(HighControlFlowSemantics, NestedCallRetainsItsPrecedingMemorySnapshot) {
  HighFunc F;
  const auto Address = HighExpr::makeConst(0x4000, 8);
  auto Store = [&](va_t Site, uint64_t Value) {
    HighStmt S;
    S.Kind = StmtKind::Store;
    S.Addr = Site;
    S.StoreAddr = Address;
    S.StoreVal = HighExpr::makeConst(Value, 8);
    return S;
  };
  auto Observe = HighExpr::makeCall(
      "observe", 0x5000,
      {HighExpr::makeConst(0, 8), HighExpr::makeConst(0x4000, 8)});
  Observe->Type = NdType::makeInt(8);
  auto Snapshot = assign(0x1004, 2, 0);
  Snapshot.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, Observe, HighExpr::makeConst(1, 8));
  F.Body = {Store(0x1000, 5), Snapshot, Store(0x1008, 7),
            result(0x100c, local(2))};
  ASSERT_EQ(execute(F, 0), 6u);
  inlineSingleDefSingleUse(F.Body);
  EXPECT_EQ(execute(F, 0), 6u);
  EXPECT_EQ(F.Body.back().RetVal->Kind, ExprKind::Var);
}

TEST(HighControlFlowSemantics, CopyCandidateCountsRetainMemorySnapshots) {
  for (unsigned Pass = 0; Pass < 3; ++Pass) {
    for (unsigned Boundary = 0; Boundary < 3; ++Boundary) {
      SCOPED_TRACE(Pass);
      SCOPED_TRACE(Boundary);
      const auto Address = HighExpr::makeConst(0x4000, 8);
      auto Store = [&](va_t Site, uint64_t Value) {
        HighStmt S;
        S.Kind = StmtKind::Store;
        S.Addr = Site;
        S.StoreAddr = Address;
        S.StoreVal = HighExpr::makeConst(Value, 8);
        return S;
      };
      auto Read = HighExpr::makeLoad(Address, NdType::makeInt(8));
      if (Boundary == 1)
        Read->MemoryOrdering = NdMemoryOrdering::Acquire;
      else if (Boundary == 2)
        Read->MemoryAddressSpace = NdMemoryAddressSpace::X86GS;
      auto Snapshot = assign(0x1004, 2, 0);
      Snapshot.Val =
          HighExpr::makeBinop(NdOp::INT_ADD, Read, HighExpr::makeConst(1, 8));
      auto Copy = assign(0x100c, 3, 0);
      Copy.Val = local(2);
      HighFunc F;
      F.Body = {Store(0x1000, 5), Snapshot, Store(0x1008, 7), Copy,
                result(0x1010, local(3))};
      if (Boundary == 0)
        ASSERT_EQ(execute(F, 0), 6u);
      if (Pass == 0)
        foldCopyChains(F);
      else if (Pass == 1)
        foldMultiUseCopies(F.Body);
      else
        inlineSingleDefSingleUse(F.Body);
      // The copy remains a read of the earlier value, across the overwrite.
      ASSERT_EQ(F.Body[3].Val->Kind, ExprKind::Var);
      EXPECT_EQ(F.Body[3].Val->Var.Id, 2u);
      EXPECT_EQ(F.Body[1].Val, Snapshot.Val);
      if (Boundary == 0)
        EXPECT_EQ(execute(F, 0), 6u);
    }
  }
}

TEST(HighControlFlowSemantics, SameRegisterAliasesPreserveExtensionSemantics) {
  for (bool AliasPass : {false, true})
    for (auto Op : {NdOp::INT_SEXT, NdOp::INT_ZEXT}) {
      HighFunc F;
      auto Narrow = machineValue(1, Arch::X64);
      Narrow.Kind = MedVar::Reg;
      Narrow.RegOff = 0;
      Narrow.Size = 4;
      auto Wide = Narrow;
      Wide.Id = 2;
      Wide.Size = 8;
      auto Set = assign(0x1000, 1, 0x80000001u);
      Set.Dst = HighExpr::makeVar(Narrow);
      Set.Val = HighExpr::makeConst(0x80000001u, 4);
      auto Extend = assign(0x1004, 2, 0);
      Extend.Dst = HighExpr::makeVar(Wide);
      Extend.Val = HighExpr::makeUnary(Op, Set.Dst);
      Extend.Val->Type = NdType::makeInt(8);
      F.Body = {Set, Extend, result(0x1008, Extend.Dst)};
      const uint64_t Expected =
          Op == NdOp::INT_SEXT ? 0xffffffff80000001ULL : 0x80000001ULL;
      ASSERT_EQ(execute(F, 0), Expected);
      if (AliasPass)
        eliminateRegAliasCopies(F);
      else
        resolveRegAliases(F.Body);
      EXPECT_EQ(execute(F, 0), Expected);
    }
}

TEST(HighControlFlowSemantics, NegativeConstantFoldingPreservesBoundaryValues) {
  for (uint64_t Constant : {UINT64_C(0x8000000000000000),
                            UINT64_C(0x8000000000000001), UINT64_MAX}) {
    for (uint64_t Input :
         {UINT64_C(0), UINT64_C(1), UINT64_C(0x7fffffffffffffff), UINT64_MAX}) {
      SCOPED_TRACE(Constant);
      SCOPED_TRACE(Input);
      HighFunc F;
      F.Body = {assign(0x1000, 1, Input),
                result(0x1004,
                       HighExpr::makeBinop(NdOp::INT_ADD, local(1),
                                           HighExpr::makeConst(Constant, 8)))};
      const uint64_t Expected = Input + Constant;
      ASSERT_EQ(execute(F, 0), Expected);
      simplifyAllExprs(F.Body);
      EXPECT_EQ(execute(F, 0), Expected);
    }
  }
}

TEST(HighControlFlowSemantics, RecoveredSwitchPreservesUnmatchedReturn) {
  HighFunc F;
  for (unsigned Case = 0; Case < 3; ++Case) {
    auto Branch = conditional(0x1000 + 4 * Case, 0x1100 + 0x100 * Case);
    Branch.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(0),
                                      HighExpr::makeConst(Case, 8));
    F.Body.push_back(std::move(Branch));
  }
  F.Body.push_back(result(0x1010, HighExpr::makeConst(99, 8)));
  for (unsigned Case = 0; Case < 3; ++Case)
    F.Body.push_back(
        result(0x1100 + 0x100 * Case, HighExpr::makeConst(Case + 10, 8)));
  for (uint64_t Input : {0, 1, 2, 3, 255})
    ASSERT_EQ(execute(F, Input), Input < 3 ? Input + 10 : 99);
  recoverSwitchStatements(F, {});
  for (uint64_t Input : {0, 1, 2, 3, 255}) {
    SCOPED_TRACE(Input);
    EXPECT_EQ(execute(F, Input), Input < 3 ? Input + 10 : 99);
  }
}

TEST(HighControlFlowSemantics, RecoveredSwitchKeepsJumpsToASharedTail) {
  // `if (x == 0) goto C0; ... return 99; C0: v = 10; goto T; ... T: return
  // v + 1;` Each case jumps to a tail that is not what follows the switch;
  // breaking out instead would skip it (as in an Authz attribute copy loop).
  HighFunc F;
  for (unsigned Case = 0; Case < 3; ++Case) {
    auto Branch = conditional(0x1000 + 4 * Case, 0x1100 + 0x100 * Case);
    Branch.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(0),
                                      HighExpr::makeConst(Case, 8));
    F.Body.push_back(std::move(Branch));
  }
  F.Body.push_back(result(0x1010, HighExpr::makeConst(99, 8)));
  for (unsigned Case = 0; Case < 3; ++Case) {
    F.Body.push_back(assign(0x1100 + 0x100 * Case, 5, 10 * (Case + 1)));
    F.Body.push_back(jump(0x1104 + 0x100 * Case, 0x1400));
  }
  F.Body.push_back(
      result(0x1400, HighExpr::makeBinop(NdOp::INT_ADD, local(5),
                                         HighExpr::makeConst(1, 8))));
  auto Expected = [](uint64_t Input) -> uint64_t {
    return Input < 3 ? 10 * (Input + 1) + 1 : 99;
  };
  for (uint64_t Input : {0, 1, 2, 3, 255})
    ASSERT_EQ(execute(F, Input), Expected(Input));
  recoverSwitchStatements(F, {});
  for (uint64_t Input : {0, 1, 2, 3, 255}) {
    SCOPED_TRACE(Input);
    EXPECT_EQ(execute(F, Input), Expected(Input));
  }
}

TEST(HighControlFlowSemantics, RecoveredSwitchKeepsAHandlerBehindIt) {
  // Every case returns, and no jump leads to what follows the last one.  It
  // is dead only when no exception dispatcher enters it either.
  for (bool Entered : {false, true}) {
    SCOPED_TRACE(Entered);
    HighFunc F;
    for (unsigned Case = 0; Case < 3; ++Case) {
      auto Branch = conditional(0x1000 + 4 * Case, 0x1100 + 0x100 * Case);
      Branch.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(0),
                                        HighExpr::makeConst(Case, 8));
      F.Body.push_back(std::move(Branch));
    }
    F.Body.push_back(jump(0x100c, 0x1400));
    for (unsigned Case = 0; Case < 4; ++Case)
      F.Body.push_back(
          result(0x1100 + 0x100 * Case, HighExpr::makeConst(Case + 10, 8)));
    F.Body.push_back(result(0x1500, HighExpr::makeConst(77, 8)));
    recoverSwitchStatements(F, Entered ? std::set<va_t>{0x1500}
                                       : std::set<va_t>{});
    ASSERT_FALSE(F.Body.empty());
    EXPECT_EQ(F.Body.front().Kind, StmtKind::Switch);
    ASSERT_EQ(F.Body.size(), Entered ? 2u : 1u);
    EXPECT_EQ(F.Body.back().Addr, Entered ? 0x1500u : 0x1000u);
    for (uint64_t Input : {0, 1, 2, 3, 255})
      EXPECT_EQ(execute(F, Input), std::min<uint64_t>(Input, 3) + 10);
  }
}

TEST(HighControlFlowSemantics, RecoveredSwitchKeepsFallthroughIntoACase) {
  // Case zero's block falls into case one's; moving case one into the switch
  // would cut that path.
  HighFunc F;
  F.Body.push_back(assign(0x0ff0, 5, 100));
  for (unsigned Case = 0; Case < 3; ++Case) {
    auto Branch = conditional(0x1000 + 4 * Case, 0x1100 + 0x100 * Case);
    Branch.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(0),
                                      HighExpr::makeConst(Case, 8));
    F.Body.push_back(std::move(Branch));
  }
  F.Body.push_back(jump(0x100c, 0x1400));
  F.Body.push_back(assign(0x1100, 5, 10));
  auto AddFive = assign(0x1200, 5, 0);
  AddFive.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(5), HighExpr::makeConst(5, 8));
  F.Body.push_back(std::move(AddFive));
  F.Body.push_back(jump(0x1204, 0x1500));
  F.Body.push_back(assign(0x1300, 5, 30));
  F.Body.push_back(jump(0x1304, 0x1500));
  F.Body.push_back(assign(0x1400, 5, 0));
  F.Body.push_back(result(0x1500, local(5)));
  auto Expected = [](uint64_t Input) -> uint64_t {
    return Input == 0 ? 15 : Input == 1 ? 105 : Input == 2 ? 30 : 0;
  };
  for (uint64_t Input : {0, 1, 2, 3})
    ASSERT_EQ(execute(F, Input), Expected(Input));
  recoverSwitchStatements(F, {});
  for (uint64_t Input : {0, 1, 2, 3}) {
    SCOPED_TRACE(Input);
    EXPECT_EQ(execute(F, Input), Expected(Input));
  }
}

/// `if (Guard) return 5; switch (x) { case 1: return 10; case 2: return 20;
/// default: return 5; }`
HighFunc guardedSwitch(ExprPtr Guard) {
  HighStmt If;
  If.Kind = StmtKind::If;
  If.Addr = 0x1000;
  If.Cond = std::move(Guard);
  If.Body = {result(0x1004, HighExpr::makeConst(5, 8))};
  HighStmt Switch;
  Switch.Kind = StmtKind::Switch;
  Switch.Addr = 0x1008;
  Switch.SwitchExpr = local(0);
  Switch.SwitchExpr->Type = NdType::makeInt(8);
  for (uint64_t Value : {1, 2}) {
    SwitchCase Case;
    Case.Value = Value;
    Case.Body = {result(0x1100 * Value, HighExpr::makeConst(10 * Value, 8))};
    Switch.Cases.push_back(std::move(Case));
  }
  Switch.DefaultBody = {result(0x1300, HighExpr::makeConst(5, 8))};
  HighFunc F;
  F.Body = {If, Switch};
  return F;
}

TEST(HighControlFlowSemantics, SwitchGuardStaysWhenACaseSatisfiesIt) {
  // `x == 1` catches a case value; erasing it would return 10 for x == 1.
  auto Key = local(0);
  Key->Type = NdType::makeInt(8);
  HighFunc F = guardedSwitch(
      HighExpr::makeBinop(NdOp::INT_EQUAL, Key, HighExpr::makeConst(1, 8)));
  auto Expected = [](uint64_t X) -> uint64_t { return X == 2 ? 20 : 5; };
  for (uint64_t X : {0, 1, 2, 3})
    ASSERT_EQ(execute(F, X), Expected(X));
  cleanupGuardBeforeSwitch(F);
  for (uint64_t X : {0, 1, 2, 3}) {
    SCOPED_TRACE(X);
    EXPECT_EQ(execute(F, X), Expected(X));
  }
}

TEST(HighControlFlowSemantics, SwitchGuardGoesWhenOnlyTheDefaultCatchesIt) {
  // `x > 2` catches no case value, so the default already covers it.
  auto Key = local(0);
  Key->Type = NdType::makeInt(8);
  HighFunc F = guardedSwitch(
      HighExpr::makeBinop(NdOp::INT_LESS, HighExpr::makeConst(2, 8), Key));
  auto Expected = [](uint64_t X) -> uint64_t {
    return X == 1 ? 10 : X == 2 ? 20 : 5;
  };
  for (uint64_t X : {0, 1, 2, 3})
    ASSERT_EQ(execute(F, X), Expected(X));
  cleanupGuardBeforeSwitch(F);
  EXPECT_EQ(F.Body.size(), 1u);
  for (uint64_t X : {0, 1, 2, 3}) {
    SCOPED_TRACE(X);
    EXPECT_EQ(execute(F, X), Expected(X));
  }
}

TEST(HighControlFlowSemantics, JumpIntoALoopBodySkipsItsTest) {
  // `goto B; while (x < 3) { B: x = x + 1; }` enters the body before the
  // first test, like a do-while. Only a jump to the header, or into a loop
  // that always runs, is what falling into the loop does.
  auto MakeLoop = [](ExprPtr Cond) {
    HighStmt Loop;
    Loop.Kind = StmtKind::While;
    Loop.Addr = 0x1100;
    Loop.LoopHeaderAddr = 0x1100;
    Loop.Cond = std::move(Cond);
    auto Step = assign(0x1104, 0, 0);
    Step.Val =
        HighExpr::makeBinop(NdOp::INT_ADD, local(0), HighExpr::makeConst(1, 8));
    Loop.Body = {Step};
    return Loop;
  };
  auto Less =
      HighExpr::makeBinop(NdOp::INT_LESS, local(0), HighExpr::makeConst(3, 8));
  auto Kept = [](const std::vector<HighStmt> &Body) {
    return !Body.empty() && Body.front().Kind == StmtKind::Goto;
  };
  std::vector<HighStmt> IntoBody = {jump(0x1000, 0x1104), MakeLoop(Less)};
  eliminateGotoToLoop(IntoBody);
  EXPECT_TRUE(Kept(IntoBody)) << "the jump skips the loop test";
  std::vector<HighStmt> ToHeader = {jump(0x1000, 0x1100), MakeLoop(Less)};
  eliminateGotoToLoop(ToHeader);
  EXPECT_FALSE(Kept(ToHeader)) << "the header runs the test either way";
  std::vector<HighStmt> Always = {jump(0x1000, 0x1104),
                                  MakeLoop(HighExpr::makeConst(1, 1))};
  eliminateGotoToLoop(Always);
  EXPECT_FALSE(Kept(Always)) << "an always-true loop skips nothing";
}

TEST(HighControlFlowSemantics, AJumpBeforeALoopKeepsItsLabel) {
  // `if (x) goto L; else y; L: goto H; H: while (1) ...`: the second jump
  // does what falling into the loop does, but the first one still enters it.
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Addr = Loop.LoopHeaderAddr = 0x1100;
  Loop.Cond = HighExpr::makeConst(1, 1);
  Loop.Body = {assign(0x1104, 0, 0)};
  auto Labelled = [](const std::vector<HighStmt> &Body, va_t Label) {
    unsigned Count = 0;
    walkStmts(Body, [&](const HighStmt &S) {
      Count += S.Kind == StmtKind::Block && S.Body.empty() && S.Addr == Label;
    });
    return Count == 1;
  };
  auto Jumps = [](const std::vector<HighStmt> &Body, va_t Target) {
    unsigned Count = 0;
    walkStmts(Body, [&](const HighStmt &S) {
      Count += S.Kind == StmtKind::Goto && S.GotoTarget == Target;
    });
    return Count;
  };
  HighStmt Enter;
  Enter.Kind = StmtKind::If;
  Enter.Addr = 0x1000;
  Enter.Cond = local(0);
  Enter.Body = {jump(0x1004, 0x1080)};

  std::vector<HighStmt> Before = {Enter, assign(0x1008, 0, 0),
                                  jump(0x1080, 0x1100), Loop};
  eliminateGotoToLoop(Before);
  EXPECT_EQ(Jumps(Before, 0x1100), 0u);
  EXPECT_EQ(Jumps(Before, 0x1080), 1u);
  EXPECT_TRUE(Labelled(Before, 0x1080));

  HighStmt Arm;
  Arm.Kind = StmtKind::If;
  Arm.Addr = 0x1010;
  Arm.Cond = local(1);
  Arm.Body = {assign(0x1014, 0, 0), jump(0x1080, 0x1100)};
  std::vector<HighStmt> InArm = {Enter, Arm, Loop};
  eliminateGotoToLoop(InArm);
  EXPECT_EQ(Jumps(InArm, 0x1100), 0u);
  EXPECT_TRUE(Labelled(InArm, 0x1080));

  // A jump nothing enters leaves nothing behind.
  std::vector<HighStmt> Alone = {assign(0x1008, 0, 0), jump(0x1080, 0x1100),
                                 Loop};
  eliminateGotoToLoop(Alone);
  EXPECT_EQ(Alone.size(), 2u);
}

TEST(HighControlFlowSemantics, SameArmsMergeOnlyWhenTheyLeave) {
  // `if (x == 1) y = y + 1; if (x == 1) y = y + 1; return y;` runs the
  // increment twice; `if (x == 1 || x == 1)` would run it once.
  auto MakeIf = [](va_t Address) {
    auto Increment = assign(Address + 4, 1, 0);
    Increment.Val =
        HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
    HighStmt If;
    If.Kind = StmtKind::If;
    If.Addr = Address;
    If.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(0),
                                  HighExpr::makeConst(1, 8));
    If.Body = {Increment};
    return If;
  };
  HighFunc F;
  F.Body = {assign(0x1000, 1, 0), MakeIf(0x1004), MakeIf(0x1010),
            result(0x1020, local(1))};
  auto Expected = [](uint64_t X) -> uint64_t { return X == 1 ? 2 : 0; };
  for (uint64_t X : {0, 1})
    ASSERT_EQ(execute(F, X), Expected(X));
  reduceSingleUseGotos(F.Body, /*SpliceRegions=*/false);
  for (uint64_t X : {0, 1}) {
    SCOPED_TRACE(X);
    EXPECT_EQ(execute(F, X), Expected(X));
  }
}

namespace {
/// if (x & 1) { v = 1; <Then> } else { <Else> }  v = v + 10;  J: return v;
/// with one arm ending in `goto J`.
HighFunc armJumpsPastAStatement(bool FromElse) {
  auto Plus10 = assign(0x1010, 1, 0);
  Plus10.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(10, 8));
  HighStmt Arms;
  Arms.Kind = StmtKind::IfElse;
  Arms.Addr = 0x1000;
  Arms.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(1, 8));
  if (FromElse) {
    Arms.Body = {assign(0x1004, 1, 1)};
    Arms.ElseBody = {assign(0x1008, 1, 3), jump(0x100c, 0x1020)};
  } else {
    // An if/else whose else arm is empty is a plain if.
    Arms.Body = {assign(0x1004, 1, 1), jump(0x1008, 0x1020)};
  }
  HighStmt Label;
  Label.Kind = StmtKind::Block;
  Label.Addr = 0x1020;
  HighFunc F;
  F.Body = {assign(0x0ffc, 1, 0), Arms, Plus10, Label,
            result(0x1024, local(1))};
  return F;
}
} // namespace

TEST(HighControlFlowSemantics, ArmJumpPastStatementsBecomesStructured) {
  for (bool FromElse : {false, true}) {
    SCOPED_TRACE(FromElse);
    HighFunc F = armJumpsPastAStatement(FromElse);
    auto Expected = [&](uint64_t X) -> uint64_t {
      if (FromElse)
        return X & 1 ? 11 : 3;
      return X & 1 ? 1 : 10;
    };
    for (uint64_t X : {0, 1})
      ASSERT_EQ(execute(F, X), Expected(X));
    reduceSingleUseGotos(F.Body, /*SpliceRegions=*/true);
    for (uint64_t X : {0, 1})
      EXPECT_EQ(execute(F, X), Expected(X)) << X;
    size_t Gotos = 0;
    walkStmts(F.Body,
              [&](const HighStmt &S) { Gotos += S.Kind == StmtKind::Goto; });
    EXPECT_EQ(Gotos, 0u);
  }
}

TEST(HighControlFlowSemantics, ArmJumpPastALoopItAloneEntersBecomesStructured) {
  // v = 0; if (x & 1) { v = 1; } else { v = 3; goto Y; }
  // X: v = v + 10; if (v < 25) goto X;  Y: return v;
  // Only the skipped statements jump to X, so they move into the then arm
  // with their loop, and the else arm's jump goes away.
  auto Plus10 = assign(0x1010, 1, 0);
  Plus10.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(10, 8));
  HighStmt Arms;
  Arms.Kind = StmtKind::IfElse;
  Arms.Addr = 0x1000;
  Arms.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(1, 8));
  Arms.Body = {assign(0x1004, 1, 1)};
  Arms.ElseBody = {assign(0x1008, 1, 3), jump(0x100c, 0x1030)};
  auto Again = conditional(0x1014, 0x1010);
  Again.Cond =
      HighExpr::makeBinop(NdOp::INT_LESS, local(1), HighExpr::makeConst(25, 8));
  HighStmt Label;
  Label.Kind = StmtKind::Block;
  Label.Addr = 0x1030;
  HighFunc F;
  F.Body = {assign(0x0ffc, 1, 0),    Arms, Plus10, Again, Label,
            result(0x1034, local(1))};
  auto Expected = [](uint64_t X) -> uint64_t { return X & 1 ? 31 : 3; };
  for (uint64_t X : {0, 1})
    ASSERT_EQ(execute(F, X), Expected(X));
  reduceSingleUseGotos(F.Body, /*SpliceRegions=*/true);
  for (uint64_t X : {0, 1})
    EXPECT_EQ(execute(F, X), Expected(X)) << X;
  size_t Exits = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    Exits += S.Kind == StmtKind::Goto && S.GotoTarget == 0x1030;
  });
  EXPECT_EQ(Exits, 0u);
}

TEST(HighControlFlowSemantics, ALandingPadOneJumpEntersKeepsItsPlace) {
  // The tail of std::panicking::panic_with_hook in an AArch64 Rust image.
  // The unwinder enters 0x1764, which only jumps to 0x1780, and it enters
  // 0x1780 from another call too.  0x1780 drops a guard and ends in
  // `brk #1`.  One jump names 0x1780, but moving its code to that jump
  // would leave no code at the address either entry resumes at.
  auto Call = [](va_t Address, const char *Callee, bool Returns) {
    HighStmt S;
    S.Kind = StmtKind::Call;
    S.Addr = Address;
    S.CallExpr = HighExpr::makeCall(Callee, 0x2000, {});
    S.CallExpr->DoesNotReturn = !Returns;
    return S;
  };
  HighStmt Trap;
  Trap.Kind = StmtKind::Call;
  Trap.Addr = 0x1784;
  Trap.CallExpr = HighExpr::makeCall("trap", 0, {HighExpr::makeConst(1, 2)});
  Trap.CallExpr->IntrinsicId = Intrinsic::Brk;
  const std::vector<HighStmt> Tail = {
      result(0x1700, local(1)), jump(0x1764, 0x1780),
      Call(0x177c, "panic_in_cleanup", /*Returns=*/false),
      Call(0x1780, "guard_drop", /*Returns=*/true), Trap};
  auto Shape = [](const std::vector<HighStmt> &Body) {
    std::vector<std::pair<unsigned, va_t>> Out;
    for (const HighStmt &S : Body)
      Out.emplace_back(static_cast<unsigned>(S.Kind), S.Addr);
    return Out;
  };
  std::vector<HighStmt> Body = Tail;
  reduceSingleUseGotos(Body, /*SpliceRegions=*/true, {0x1764, 0x1780});
  EXPECT_EQ(Shape(Body), Shape(Tail));
  // A copy of 0x1780's code in place of the jump would leave the original
  // unreferenced after a terminator, and dead-code elimination removes it.
  Body = Tail;
  duplicateSmallReturnTails(Body, /*PrintedSize=*/false, {0x1764, 0x1780});
  EXPECT_EQ(Shape(Body), Shape(Tail));
}

TEST(HighControlFlowSemantics, APadsFirstReadFoldsBehindAnAnchor) {
  // The pad at 0xDD9C of std::panicking::panic_handler's closure loads a
  // slot that only its first test reads.  The read moves into the test, and
  // an anchor keeps 0xDD9C, where the unwinder enters.
  HighStmt Panic;
  Panic.Kind = StmtKind::Call;
  Panic.Addr = 0xdd98;
  Panic.CallExpr = HighExpr::makeCall("panic_with_hook", 0x2000, {});
  Panic.CallExpr->DoesNotReturn = true;
  HighStmt Read = assign(0xdd9c, 2, 0);
  Read.Val = HighExpr::makeLoad(local(3), NdType::makeInt(8));
  HighStmt Test;
  Test.Kind = StmtKind::If;
  Test.Addr = 0xdda4;
  Test.Cond =
      HighExpr::makeBinop(NdOp::INT_SLESS, local(2), HighExpr::makeConst(1, 8));
  Test.Body = {result(0xddc0, HighExpr::makeConst(0, 8))};
  std::vector<HighStmt> Body = {Panic, Read, Test,
                                result(0xdda8, HighExpr::makeConst(1, 8))};
  reduceSingleUseGotos(Body, /*SpliceRegions=*/false, {0xdd9c});
  ASSERT_EQ(Body.size(), 4u);
  EXPECT_EQ(Body[1].Kind, StmtKind::Block);
  EXPECT_EQ(Body[1].Addr, 0xdd9cu);
  ASSERT_EQ(Body[2].Kind, StmtKind::If);
  bool ReadsTheSlot = false, ReadsTheTemporary = false;
  std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &E) {
    if (!E)
      return;
    ReadsTheSlot |= E->Kind == ExprKind::Load;
    ReadsTheTemporary |= E->Kind == ExprKind::Var && E->Var.Id == 2;
    for (const ExprPtr &Operand : E->Operands)
      Visit(Operand);
  };
  Visit(Body[2].Cond);
  EXPECT_TRUE(ReadsTheSlot);
  EXPECT_FALSE(ReadsTheTemporary);
}

TEST(HighControlFlowSemantics,
     IndependentEntriesSurviveRepeatedDeadCodeCleanup) {
  // The dispatcher may enter any block after the ordinary entry returns.
  // Folding away its first copy must leave each block's original entry
  // usable, including during the later DCE rounds after goto reduction.
  for (Arch Architecture : {Arch::X86, Arch::X64, Arch::ARM, Arch::AArch64}) {
    SCOPED_TRACE(static_cast<int>(Architecture));
    const auto &Registers = getTargetRegInfo(Architecture);
    MedFunc Med;
    Med.Entry = 0x1000;
    Med.Name = "independent_entries";
    Med.ReturnType = NdType::makeInt(4);
    for (unsigned I = 0; I != 33; ++I) {
      MedBlock Block;
      Block.Id = I;
      Block.StartAddr = Med.Entry + I * 0x20;
      Block.EndAddr = Block.StartAddr + 0x10;
      MedOp Copy;
      Copy.Opcode = NdOp::COPY;
      Copy.Addr = Block.StartAddr;
      Copy.Output.Kind = MedVar::Reg;
      Copy.Output.RegOff = Registers.IntReturnReg;
      Copy.Output.Id = I + 1;
      Copy.Output.SSAVer = 1;
      Copy.Output.Size = 4;
      Copy.Output.TheArch = Architecture;
      Copy.addInput(MedVar::makeConst(I + 7, 4));
      MedOp Return;
      Return.Opcode = NdOp::RETURN;
      Return.Addr = Block.StartAddr + 4;
      MedVar Returned = Copy.Output;
      if (!Registers.ReturnOperandIsValue) {
        Returned.Id = 1000;
        Returned.RegOff = Registers.LinkRegister;
        Returned.SSAVer = 0;
        Returned.Size = Registers.PointerSize;
      }
      Return.addInput(Returned);
      Block.Ops = {Copy, Return};
      Med.Blocks.push_back(std::move(Block));
    }
    MedToHighConverter Converter;
    const HighFunc High = Converter.convert(Med, Architecture);
    EXPECT_EQ(execute(High, 0), 7u);
    for (unsigned I = 1; I != Med.Blocks.size(); ++I) {
      SCOPED_TRACE(I);
      HighFunc Entered = High;
      Entered.Body.insert(Entered.Body.begin(),
                          jump(0, Med.Blocks[I].StartAddr));
      EXPECT_EQ(execute(Entered, 0, true), I + 7u);
    }
  }
}

TEST(HighControlFlowSemantics, AJumpTailKeepsTheLandingPadsAroundIt) {
  // 0x1764 is a landing pad whose code is `goto 0x1780`; 0x1768 jumps there
  // too.  0x1780 sets v1 and goes on to 0x17a0.
  HighStmt Panic;
  Panic.Kind = StmtKind::Call;
  Panic.Addr = 0x177c;
  Panic.CallExpr = HighExpr::makeCall("panic_in_cleanup", 0x2000, {});
  Panic.CallExpr->DoesNotReturn = true;
  HighStmt Join;
  Join.Kind = StmtKind::Block;
  Join.Addr = 0x17a0;
  const std::vector<HighStmt> Tail = {result(0x1700, local(1)),
                                      jump(0x1764, 0x1780),
                                      jump(0x1768, 0x1780),
                                      Panic,
                                      assign(0x1780, 1, 1),
                                      jump(0x1784, 0x17a0),
                                      Join,
                                      result(0x17a4, local(1))};
  auto Shape = [](const std::vector<HighStmt> &Body) {
    std::vector<std::pair<unsigned, va_t>> Out;
    for (const HighStmt &S : Body)
      Out.emplace_back(static_cast<unsigned>(S.Kind), S.Addr);
    return Out;
  };
  // A pad that two jumps reach is no tail to copy to them.
  std::vector<HighStmt> Body = Tail;
  EXPECT_FALSE(duplicateSmallJumpTails(Body, {0x1780}));
  EXPECT_EQ(Shape(Body), Shape(Tail));
  // A pad that jumps to a tail keeps its address ahead of the copy.
  Body = Tail;
  ASSERT_TRUE(duplicateSmallJumpTails(Body, {0x1764}));
  ASSERT_GE(Body.size(), 3u);
  EXPECT_EQ(Body[1].Kind, StmtKind::Block);
  EXPECT_EQ(Body[1].Addr, 0x1764u);
  EXPECT_EQ(Body[2].Kind, StmtKind::Assign);
}

TEST(HighControlFlowSemantics, ArmJumpingBackAfterWorkBecomesALoop) {
  // v = x; X: v = v + 1; if (v < 5) { v = v + 1; goto X; }  return v;
  auto Bump = [](va_t Address) {
    auto S = assign(Address, 1, 0);
    S.Val =
        HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
    return S;
  };
  auto Start = assign(0x0ffc, 1, 0);
  Start.Val = local(0);
  HighStmt Again;
  Again.Kind = StmtKind::If;
  Again.Addr = 0x1004;
  Again.Cond =
      HighExpr::makeBinop(NdOp::INT_LESS, local(1), HighExpr::makeConst(5, 8));
  Again.Body = {Bump(0x1008), jump(0x100c, 0x1000)};
  HighFunc F;
  F.Body = {Start, Bump(0x1000), Again, result(0x1010, local(1))};
  auto Expected = [](uint64_t X) -> uint64_t {
    uint64_t V = X + 1;
    while (V < 5)
      V += 2;
    return V;
  };
  for (uint64_t X : {0, 3, 10})
    ASSERT_EQ(execute(F, X), Expected(X));
  loopsForArmsJumpingBack(F.Body);
  for (uint64_t X : {0, 3, 10})
    EXPECT_EQ(execute(F, X), Expected(X)) << X;
  size_t Jumps = 0;
  walkStmts(F.Body,
            [&](const HighStmt &S) { Jumps += S.Kind == StmtKind::Goto; });
  EXPECT_EQ(Jumps, 0u);
}

TEST(HighControlFlowSemantics, EnteredDoWhileKeepsItsShape) {
  // `goto X; Top: do { y = y + 1; X: } while (y != 3); if (x) goto Top;`
  // The jump to Top runs the body before the test; `while (y != 3)` would
  // test first.
  auto Increment = assign(0x1104, 1, 0);
  Increment.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
  HighStmt Label;
  Label.Kind = StmtKind::Block;
  Label.Addr = 0x1108;
  HighStmt Loop;
  Loop.Kind = StmtKind::DoWhile;
  Loop.Addr = 0x1100;
  Loop.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(1),
                                  HighExpr::makeConst(3, 8));
  Loop.Body = {Increment, Label};
  HighFunc F;
  F.Body = {jump(0x1004, 0x1108), Loop, conditional(0x1150, 0x1100),
            result(0x1200, local(1))};
  reduceSingleUseGotos(F.Body, /*SpliceRegions=*/false);
  bool TestsFirst = false;
  walkStmts(F.Body, [&](const HighStmt &S) {
    TestsFirst |= S.Kind == StmtKind::While && S.Addr == 0x1100;
  });
  EXPECT_FALSE(TestsFirst) << "a re-entry at Top would skip the increment";
}

TEST(HighControlFlowSemantics, SiblingSkipsKeepTheirOwnEdgeCopies) {
  // `if (x == 1) { v = 10; goto S; } if (x == 2) { v = 20; goto S; } v = 30;
  // S: return v;` Merging the guards into one would give x == 2 the first
  // guard's copy.
  auto Guard = [](va_t Address, uint64_t Value, uint64_t Copy) {
    HighStmt If;
    If.Kind = StmtKind::If;
    If.Addr = Address;
    If.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(0),
                                  HighExpr::makeConst(Value, 8));
    auto EdgeCopy = assign(Address + 4, 1, Copy);
    EdgeCopy.IsPhiCopy = true;
    If.Body = {EdgeCopy, jump(Address + 8, 0x1100)};
    return If;
  };
  HighFunc F;
  F.Body = {Guard(0x1000, 1, 10), Guard(0x1010, 2, 20), assign(0x1020, 1, 30),
            result(0x1100, local(1))};
  auto Expected = [](uint64_t X) -> uint64_t {
    return X == 1 ? 10 : X == 2 ? 20 : 30;
  };
  for (uint64_t X : {0, 1, 2})
    ASSERT_EQ(execute(F, X), Expected(X));
  invertSkipGotos(F);
  for (uint64_t X : {0, 1, 2}) {
    SCOPED_TRACE(X);
    EXPECT_EQ(execute(F, X), Expected(X));
  }
}

TEST(HighControlFlowSemantics, SiblingSkipsKeepSharedReadersOutsideThePrefix) {
  // `v = 9; if (x) goto S; v = x + 7; if (v + v) goto S; S: return v + v;`
  // Both reads in the second guard and the later return share one expression
  // graph. The return still reads the prefix value outside the erased range.
  for (bool Late : {false, true}) {
    SCOPED_TRACE(Late);
    for (bool ReadOutside : {false, true}) {
      SCOPED_TRACE(ReadOutside);
      const auto Read = HighExpr::makeBinop(NdOp::INT_ADD, local(1), local(1));
      auto Prefix = assign(0x1008, 1, 0);
      Prefix.Val = HighExpr::makeBinop(NdOp::INT_ADD, local(0),
                                       HighExpr::makeConst(7, 8));
      auto Second = conditional(0x100c, 0x1100);
      Second.Cond = Read;
      HighFunc F;
      F.Body = {
          assign(0x1000, 1, 9), conditional(0x1004, 0x1100), Prefix, Second,
          result(0x1100, ReadOutside ? Read : HighExpr::makeConst(33, 8))};
      auto Expected = [&](uint64_t X) -> uint64_t {
        return ReadOutside ? (X ? 18 : 14) : 33;
      };
      for (uint64_t X : {0, 1, 2})
        ASSERT_EQ(execute(F, X), Expected(X));
      for (unsigned Pass = 0; Pass != 2; ++Pass) {
        SCOPED_TRACE(Pass);
        if (Late)
          invertSkipGotos(F);
        else
          structureIfElse(F, 10);
        for (uint64_t X : {0, 1, 2})
          EXPECT_EQ(execute(F, X), Expected(X));
      }
      // The early structurer can assemble the arms before testing sibling
      // skips. The late entry point still sees the directly foldable pair.
      if (Late && !ReadOutside) {
        bool HasPrefix = false;
        walkStmts(F.Body, [&](const HighStmt &S) {
          HasPrefix |= S.Kind == StmtKind::Assign && S.Addr == 0x1008;
        });
        EXPECT_FALSE(HasPrefix);
      }
    }
  }
}

namespace {
// `if (Condition) goto Target;` and `local(Id) = Value;`, the statements a
// run of sibling skips is made of.
HighStmt skipIf(va_t Address, ExprPtr Condition, va_t Target) {
  HighStmt S = conditional(Address, Target);
  S.Cond = std::move(Condition);
  return S;
}
HighStmt setLocal(va_t Address, int Id, ExprPtr Value) {
  HighStmt S = assign(Address, Id, 0);
  S.Val = std::move(Value);
  return S;
}
ExprPtr plusConstant(ExprPtr Value, uint64_t Addend) {
  return HighExpr::makeBinop(NdOp::INT_ADD, std::move(Value),
                             HighExpr::makeConst(Addend, 8));
}
ExprPtr equalsConstant(ExprPtr Value, uint64_t Constant) {
  return HighExpr::makeBinop(NdOp::INT_EQUAL, std::move(Value),
                             HighExpr::makeConst(Constant, 8));
}
bool hasStatementAt(const HighFunc &F, va_t Address) {
  bool Found = false;
  walkStmts(F.Body, [&](const HighStmt &S) { Found |= S.Addr == Address; });
  return Found;
}
} // namespace

TEST(HighControlFlowSemantics, SiblingSkipsForgetAReaderAnEarlierFoldErased) {
  // `w = 3; if (x == 1) goto T; d = w + 1; if (x == 2) goto T; w = x + 9;
  // if (w == 12) goto T; return 1; T: return 2;` Folding the first two
  // guards erases `d = w + 1`, the one reader of w outside the last guard and
  // its prefix, so those fold into the same test as well.
  for (bool Nested : {false, true})
    // A second guard that repeats the first is erased without a merged test.
    for (bool Repeated : {false, true}) {
      SCOPED_TRACE(Nested);
      SCOPED_TRACE(Repeated);
      // Nested, the first two guards stand in a block of their own, which is
      // folded before the list around it.
      std::vector<HighStmt> First = {
          skipIf(0x1000, equalsConstant(local(0), 1), 0x1100),
          setLocal(0x1004, 3, plusConstant(local(2), 1)),
          skipIf(0x1008, equalsConstant(local(0), Repeated ? 1 : 2), 0x1100)};
      HighFunc F;
      F.Body = {assign(0x0ff0, 2, 3)};
      if (Nested) {
        HighStmt Block;
        Block.Kind = StmtKind::Block;
        Block.Body = First;
        F.Body.push_back(Block);
        F.Body.push_back(skipIf(0x100a, equalsConstant(local(0), 4), 0x1100));
      } else {
        F.Body.insert(F.Body.end(), First.begin(), First.end());
      }
      F.Body.push_back(setLocal(0x100c, 2, plusConstant(local(0), 9)));
      F.Body.push_back(skipIf(0x1010, equalsConstant(local(2), 12), 0x1100));
      F.Body.push_back(result(0x1014, HighExpr::makeConst(1, 8)));
      F.Body.push_back(result(0x1100, HighExpr::makeConst(2, 8)));
      auto Expected = [&](uint64_t X) -> uint64_t {
        return X == 1 || (!Repeated && X == 2) || X == 3 || (Nested && X == 4)
                   ? 2
                   : 1;
      };
      for (uint64_t X = 0; X != 8; ++X)
        ASSERT_EQ(execute(F, X), Expected(X));
      invertSkipGotos(F);
      for (uint64_t X = 0; X != 8; ++X) {
        SCOPED_TRACE(X);
        EXPECT_EQ(execute(F, X), Expected(X));
      }
      EXPECT_FALSE(hasStatementAt(F, 0x1004));
      EXPECT_FALSE(hasStatementAt(F, 0x100c))
          << "the erased reader of w still kept its last assignment";
    }
}

TEST(HighControlFlowSemantics, SiblingSkipsCountWhatAMergedGuardReads) {
  // `w = 4; if (x == 1) goto T; v = w + 1; if (v == 9) goto T; w = x + 3;
  // if (w == 6) goto T; return 1; T: return 2;` The first two guards fold
  // into `x == 1 || w + 1 == 9`, which reads w outside the last guard and
  // its prefix: `w = x + 3` stays an assignment.
  for (bool Nested : {false, true}) {
    SCOPED_TRACE(Nested);
    std::vector<HighStmt> First = {
        skipIf(0x1000, equalsConstant(local(0), 1), 0x1100),
        setLocal(0x1004, 1, plusConstant(local(2), 1)),
        skipIf(0x1008, equalsConstant(local(1), 9), 0x1100)};
    HighFunc F;
    F.Body = {assign(0x0ff0, 2, 4)};
    if (Nested) {
      HighStmt Block;
      Block.Kind = StmtKind::Block;
      Block.Body = First;
      F.Body.push_back(Block);
      F.Body.push_back(skipIf(0x100a, equalsConstant(local(0), 5), 0x1100));
    } else {
      F.Body.insert(F.Body.end(), First.begin(), First.end());
    }
    F.Body.push_back(setLocal(0x100c, 2, plusConstant(local(0), 3)));
    F.Body.push_back(skipIf(0x1010, equalsConstant(local(2), 6), 0x1100));
    F.Body.push_back(result(0x1014, HighExpr::makeConst(1, 8)));
    F.Body.push_back(result(0x1100, HighExpr::makeConst(2, 8)));
    auto Expected = [&](uint64_t X) -> uint64_t {
      return X == 1 || X == 3 || (Nested && X == 5) ? 2 : 1;
    };
    for (uint64_t X = 0; X != 8; ++X)
      ASSERT_EQ(execute(F, X), Expected(X));
    invertSkipGotos(F);
    for (uint64_t X = 0; X != 8; ++X) {
      SCOPED_TRACE(X);
      EXPECT_EQ(execute(F, X), Expected(X));
    }
    EXPECT_FALSE(hasStatementAt(F, 0x1004));
    EXPECT_TRUE(hasStatementAt(F, 0x100c))
        << "the merged guard's read of w was not counted";
  }
}

TEST(HighControlFlowSemantics, NestedSiblingSkipsKeepAReaderInTheListAround) {
  // `w = 0; { if (x == 1) goto T; w = x + 5; if (w == 7) goto T; }
  // return w + 100; T: return 2;` The return reads w from the list around
  // the block: folding the guards would erase the assignment it reads.
  for (bool Late : {false, true}) {
    SCOPED_TRACE(Late);
    HighStmt Block;
    Block.Kind = StmtKind::Block;
    Block.Body = {skipIf(0x1000, equalsConstant(local(0), 1), 0x1100),
                  setLocal(0x1004, 2, plusConstant(local(0), 5)),
                  skipIf(0x1008, equalsConstant(local(2), 7), 0x1100)};
    HighFunc F;
    F.Body = {assign(0x0ff0, 2, 0), Block,
              result(0x1020, plusConstant(local(2), 100)),
              result(0x1100, HighExpr::makeConst(2, 8))};
    auto Expected = [](uint64_t X) -> uint64_t {
      return X == 1 || X == 2 ? 2 : X + 105;
    };
    for (uint64_t X = 0; X != 6; ++X)
      ASSERT_EQ(execute(F, X), Expected(X));
    if (Late)
      invertSkipGotos(F);
    else
      structureIfElse(F, 10);
    for (uint64_t X = 0; X != 6; ++X) {
      SCOPED_TRACE(X);
      EXPECT_EQ(execute(F, X), Expected(X));
    }
  }
}

TEST(HighControlFlowSemantics, EnteredNopStillFallsIntoTheNextBlock) {
  // `if (x == 1) goto Y; goto X; return 7; Y: ; X: v = 1; return v + 10;`
  // The jump to Y runs into X, so X is not reached by jumps alone.
  HighStmt Entry;
  Entry.Kind = StmtKind::Nop;
  Entry.Addr = 0x1100;
  auto Test = conditional(0x1000, 0x1100);
  Test.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(1, 8));
  HighFunc F;
  F.Body = {Test,
            jump(0x1004, 0x1108),
            result(0x1008, HighExpr::makeConst(7, 8)),
            Entry,
            assign(0x1108, 1, 1),
            result(0x110c, HighExpr::makeBinop(NdOp::INT_ADD, local(1),
                                               HighExpr::makeConst(10, 8)))};
  for (uint64_t X : {0, 1})
    ASSERT_EQ(execute(F, X), std::optional<uint64_t>(11));
  reduceSingleUseGotos(F.Body, /*SpliceRegions=*/false);
  for (uint64_t X : {0, 1}) {
    SCOPED_TRACE(X);
    EXPECT_EQ(execute(F, X), std::optional<uint64_t>(11));
  }
}

TEST(HighControlFlowSemantics, SwitchCleanupPreservesContinuationPaths) {
  for (StmtKind Exit : {StmtKind::Break, StmtKind::Goto, StmtKind::Return}) {
    for (bool HasDefault : {false, true}) {
      HighFunc F;
      HighStmt Switch;
      Switch.Kind = StmtKind::Switch;
      Switch.SwitchExpr = local(0);
      HighStmt End;
      End.Kind = Exit;
      End.GotoTarget = 0x1200;
      End.RetVal = HighExpr::makeConst(10, 8);
      SwitchCase Case;
      Case.Value = 0;
      Case.Body = {End};
      Switch.Cases.push_back(Case);
      if (HasDefault)
        Switch.DefaultBody = {End};
      F.Body = {Switch, result(0x1200, HighExpr::makeConst(99, 8))};
      const auto Matching = execute(F, 0);
      const auto Unmatched = execute(F, 1);
      removeUnreachableCode(F.Body);
      EXPECT_EQ(execute(F, 0), Matching);
      EXPECT_EQ(execute(F, 1), Unmatched);
      if (Exit == StmtKind::Return && HasDefault)
        EXPECT_EQ(F.Body.size(), 1u);
    }
  }
}

TEST(HighControlFlowSemantics,
     UnreachableCleanupDropsOnlyUnreferencedReturnsAfterSourceTraps) {
  for (const auto Id : {Intrinsic::Ud2, Intrinsic::Brk, Intrinsic::Hlt_A64}) {
    SCOPED_TRACE(static_cast<unsigned>(Id));
    HighStmt Trap;
    Trap.Kind = StmtKind::Call;
    Trap.Addr = 0x1000;
    Trap.CallExpr = HighExpr::makeCall("trap", 0, {});
    Trap.CallExpr->IntrinsicId = Id;
    auto UnknownReturn = result(0x1004, HighExpr::makeUndef(8));
    std::vector<HighStmt> Body{Trap, UnknownReturn};
    removeUnreachableCode(Body);
    ASSERT_EQ(Body.size(), 1u);
    EXPECT_EQ(Body.front().Kind, StmtKind::Call);

    Body = {conditional(0xffc, 0x1004), Trap, UnknownReturn};
    removeUnreachableCode(Body);
    ASSERT_EQ(Body.size(), 3u)
        << "a branch may enter the return after the trap";
  }

  for (const auto Id : {Intrinsic::Int3, Intrinsic::ArmBkpt, Intrinsic::ArmHlt,
                        Intrinsic::ArmUdf}) {
    SCOPED_TRACE(static_cast<unsigned>(Id));
    HighStmt Resumable;
    Resumable.Kind = StmtKind::Call;
    Resumable.Addr = 0x1000;
    Resumable.CallExpr = HighExpr::makeCall("resumable_trap", 0, {});
    Resumable.CallExpr->IntrinsicId = Id;
    std::vector<HighStmt> Body{Resumable,
                               result(0x1004, HighExpr::makeUndef(8))};
    removeUnreachableCode(Body);
    EXPECT_EQ(Body.size(), 2u)
        << "a resumable trap must retain its following return";
  }
}

TEST(HighControlFlowSemantics, AJumpCanEnterTheLoopTestAfterAReturn) {
  // The loop's statement and original test have distinct addresses.
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Addr = 0x1100;
  Loop.LoopHeaderAddr = 0x1110;
  Loop.Cond = local(1);
  Loop.Body = {result(0x1114, local(0))};
  HighStmt Branch;
  Branch.Kind = StmtKind::If;
  Branch.Addr = 0x1080;
  Branch.Cond = local(0);
  Branch.Body = {Loop};
  for (bool Enter : {false, true}) {
    SCOPED_TRACE(Enter);
    const va_t Target = Enter ? Loop.LoopHeaderAddr : 0x1200;
    std::vector<HighStmt> Body{conditional(0x1000, Target),
                               result(0x1004, local(0)), assign(0x1008, 1, 42),
                               Branch, result(0x1200, local(1))};
    removeUnreachableCode(Body);
    ASSERT_EQ(Body.size(), Enter ? 4u : 3u);
    EXPECT_EQ(Body.back().Addr, 0x1200u);
    if (Enter) {
      ASSERT_EQ(Body[2].Body.size(), 1u);
      EXPECT_EQ(Body[2].Body.front().LoopHeaderAddr, Loop.LoopHeaderAddr);
    }

    // A later cleanup can discard a closed branch after a jump.
    // The nested test is also an external entry for that decision.
    Body = {jump(0x1000, Target), Branch, result(0x1200, local(1))};
    removeUnreachableCode(Body);
    ASSERT_EQ(Body.size(), Enter ? 3u : 2u);
    EXPECT_EQ(Body.back().Addr, 0x1200u);
    if (Enter)
      EXPECT_EQ(Body[1].Addr, Branch.Addr);
  }
}

TEST(HighControlFlowSemantics,
     UnreachableCleanupPreservesIncomingTailBranches) {
  HighFunc F;
  auto First = conditional(0x1000, 0x1100);
  First.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(1, 8));
  auto Second = conditional(0x1004, 0x1200);
  Second.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(2, 8));
  F.Body = {First,
            Second,
            result(0x1008, HighExpr::makeConst(7, 8)),
            assign(0x1010, 1, 99),
            assign(0x1100, 1, 11),
            result(0x1104, local(1)),
            assign(0x1110, 1, 99),
            assign(0x1200, 1, 22),
            result(0x1204, local(1)),
            assign(0x1210, 1, 99)};
  for (uint64_t Input : {0, 1, 2})
    ASSERT_EQ(execute(F, Input), Input == 0 ? 7u : Input * 11);
  removeUnreachableCode(F.Body);
  expectUniqueGotoTargets(F);
  for (uint64_t Input : {0, 1, 2})
    EXPECT_EQ(execute(F, Input), Input == 0 ? 7u : Input * 11);
  walkStmts(F.Body, [&](const HighStmt &S) {
    EXPECT_NE(S.Addr, 0x1010u);
    EXPECT_NE(S.Addr, 0x1110u);
    EXPECT_NE(S.Addr, 0x1210u);
  });
}

TEST(HighControlFlowSemantics, UnreachableCleanupKeepsNestedIncomingEntries) {
  for (unsigned Edge = 0; Edge < 5; ++Edge) {
    SCOPED_TRACE(Edge);
    HighStmt Container;
    Container.Kind = StmtKind::IfElse;
    Container.Addr = 0x1100;
    Container.Cond = local(0);
    std::vector<HighStmt> Tail{result(0x1100, HighExpr::makeConst(1, 8)),
                               assign(0x1104, 1, 99), result(0x1108, local(1))};
    switch (Edge) {
    case 0:
      Container.Body = Tail;
      break;
    case 1:
      Container.ElseBody = Tail;
      break;
    case 2:
      Container.Kind = StmtKind::Switch;
      Container.SwitchExpr = local(0);
      Container.Cases.emplace_back();
      Container.Cases.back().Body = Tail;
      break;
    case 3:
      Container.Kind = StmtKind::Switch;
      Container.SwitchExpr = local(0);
      Container.DefaultBody = Tail;
      break;
    case 4:
      Container.Kind = StmtKind::CxxTry;
      Container.EHClauses.emplace_back();
      Container.EHClauses.back().Kind = HighEHClauseKind::CxxCatch;
      Container.EHClauseBodies.push_back(Tail);
      break;
    }
    HighFunc F;
    F.Body = {conditional(0x1000, 0x1104),
              result(0x1004, HighExpr::makeConst(7, 8)), Container};
    removeUnreachableCode(F.Body);
    expectUniqueGotoTargets(F);
    bool FoundValue = false;
    walkStmts(F.Body, [&](const HighStmt &S) {
      if (S.Addr == 0x1104) {
        ASSERT_EQ(S.Kind, StmtKind::Assign);
        ASSERT_TRUE(S.Val);
        EXPECT_EQ(S.Val->ConstVal, 99u);
        FoundValue = true;
      }
    });
    EXPECT_TRUE(FoundValue);
  }
}

TEST(HighControlFlowSemantics, ArgumentValueDoesNotMakeFrameStoreDead) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64}) {
    const auto &TRI = getTargetRegInfo(Architecture);
    for (uint64_t FrameRegister : {TRI.StackPointer, TRI.FramePointer}) {
      for (bool ReadAfterCall : {false, true}) {
        for (uint64_t Argument : {5, 7}) {
          SCOPED_TRACE(static_cast<int>(Architecture));
          SCOPED_TRACE(FrameRegister);
          SCOPED_TRACE(ReadAfterCall);
          SCOPED_TRACE(Argument);
          MedFunc M;
          M.Entry = 0x1000;
          M.Name = "observable_frame_store";
          M.ReturnType = NdType::makeInt(8, false);
          auto Frame = machineValue(20, Architecture);
          Frame.Kind = MedVar::Reg;
          Frame.RegOff = FrameRegister;
          auto Return = machineValue(21, Architecture);
          Return.Kind = MedVar::Reg;
          Return.RegOff = TRI.IntReturnReg;
          MedBlock Block;
          Block.Id = 0;
          Block.StartAddr = M.Entry;
          Block.Ops.push_back(operation(NdOp::STORE, 0x1000, {},
                                        {Frame, MedVar::makeConst(99, 8)}));
          Block.Ops.push_back(operation(NdOp::STORE, 0x1004, {},
                                        {Frame, MedVar::makeConst(5, 8)}));
          auto Call = operation(NdOp::CALL, 0x1008, Return,
                                {MedVar::makeConst(0x2000, 8),
                                 MedVar::makeConst(Argument, 8), Frame});
          auto Hint = std::make_shared<SourceCallTypeHint>();
          Hint->Signature.ReturnType = M.ReturnType;
          Hint->Signature.Parameters = {
              {"value", M.ReturnType, {}},
              {"address", NdType::makePtr(M.ReturnType), {}}};
          Call.SourceCallHint = Hint;
          Block.Ops.push_back(Call);
          if (ReadAfterCall) {
            auto Loaded = Return;
            Loaded.Id = 22;
            Block.Ops.push_back(operation(NdOp::LOAD, 0x100c, Loaded, {Frame}));
            Return = Loaded;
          }
          Block.Ops.push_back(operation(NdOp::RETURN, 0x1010, {}, {Return}));
          M.Blocks.push_back(std::move(Block));
          const std::map<va_t, std::string> Names{{0x2000, "observe"}};
          MedToHighConverter Converter;
          Converter.setFuncNames(&Names);
          auto F = Converter.convert(M, Architecture);
          EXPECT_EQ(execute(F, 0), 5u);
        }
      }
    }
  }
}

TEST(HighControlFlowSemantics, DeadValueCyclesAndLongChainsKeepBranchEntries) {
  HighFunc F;
  F.Body = {jump(0x1000, 0x1010), assign(0x1010, 1, 7)};
  for (unsigned I = 2; I <= 64; ++I) {
    auto Copy = assign(0x1010 + I * 4, I, 0);
    Copy.Val = local(I - 1);
    F.Body.push_back(Copy);
  }
  F.Body.push_back(assign(0x1200, 65, 1));
  F.Body.push_back(assign(0x1204, 66, 2));
  auto A = assign(0x1208, 65, 0);
  A.Val = local(66);
  auto B = assign(0x120c, 66, 0);
  B.Val = local(65);
  F.Body.push_back(A);
  F.Body.push_back(B);
  F.Body.push_back(result(0x1300, HighExpr::makeConst(73, 8)));
  EXPECT_EQ(execute(F, 0), 73U);
  eliminateUnusedValues(F.Body);
  EXPECT_EQ(execute(F, 0), 73U);
  expectUniqueGotoTargets(F);
  walkStmts(F.Body,
            [&](const HighStmt &S) { EXPECT_NE(S.Kind, StmtKind::Assign); });
}

TEST(HighControlFlowSemantics, StackCheckNameDoesNotAuthorizeDeletingCalls) {
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    MedFunc M;
    M.Name = "observable_named_call";
    M.Entry = 0x1000;
    M.ReturnType = NdType::makeInt(8, false);
    MedBlock Block;
    Block.Id = 0;
    Block.StartAddr = M.Entry;
    auto Call =
        operation(NdOp::CALL, 0x1000, {}, {MedVar::makeConst(0x2000, 8)});
    auto Hint = std::make_shared<SourceCallTypeHint>();
    Hint->Signature.ReturnType = NdType::makeVoid();
    Call.SourceCallHint = Hint;
    Block.Ops = {
        Call, operation(NdOp::RETURN, 0x1004, {}, {MedVar::makeConst(73, 8)})};
    M.Blocks = {Block};
    for (const char *Name : {"__stack_chk_fail", "app_stack_chk_fail_audit"}) {
      const std::map<va_t, std::string> Names{{0x2000, Name}};
      MedToHighConverter Converter;
      Converter.setFuncNames(&Names);
      auto F = Converter.convert(M, Architecture);
      unsigned Calls = 0;
      walkStmts(F.Body, [&](const HighStmt &S) {
        forEachExpr(S, [&](const ExprPtr &E) {
          if (E && E->Kind == ExprKind::Call && E->CallTarget == Name)
            ++Calls;
        });
      });
      EXPECT_EQ(Calls, 1U) << Name;
    }
  }
}

TEST(HighControlFlowSemantics, LateLoadWithMaximumIdAndVersion) {
  constexpr int Last = std::numeric_limits<int>::max();
  auto Read = assign(0x1000, Last, 0);
  Read.Dst->Var.SSAVer = Last;
  Read.Val = HighExpr::makeLoad(local(9), Read.Dst->Type);
  auto Use = local(Last);
  Use->Var.SSAVer = Last;
  HighFunc F;
  F.Body = {Read, result(0x1004, Use)};
  ASSERT_TRUE(inlineAdjacentLoads(F));
  ASSERT_EQ(F.Body.size(), 1u);
  EXPECT_EQ(F.Body.front().RetVal, Read.Val);
}

TEST(HighControlFlowSemantics, LiveDefinitionWithMaximumIdAndVersion) {
  constexpr int Last = std::numeric_limits<int>::max();
  auto Copy = assign(0x1004, Last, 0);
  Copy.Dst->Var.SSAVer = Last;
  Copy.Val = local(1);
  auto Use = local(Last);
  Use->Var.SSAVer = Last;
  HighFunc F;
  F.Body = {assign(0x1000, 1, 42), Copy, assign(0x1008, Last, 7),
            result(0x100c, Use)};
  // Only the last SSA version is live. Follow its input, not version zero.
  eliminateUnusedValues(F.Body);
  ASSERT_EQ(F.Body.size(), 3u);
  EXPECT_EQ(F.Body[0].Dst->Var.Id, 1);
  EXPECT_EQ(F.Body[1].Dst->Var.SSAVer, Last);
}

TEST(HighControlFlowSemantics, LiveValueCyclesAndNestedEffectsSurviveDCE) {
  for (unsigned Sink = 0; Sink < 5; ++Sink) {
    SCOPED_TRACE(Sink);
    HighFunc F;
    F.Body = {assign(0x1000, 1, 7), assign(0x1004, 2, 9)};
    auto A = assign(0x1008, 1, 0);
    A.Val = local(2);
    auto B = assign(0x100c, 2, 0);
    B.Val = local(1);
    F.Body.push_back(A);
    F.Body.push_back(B);
    auto Root = result(0x1010, local(2));
    if (Sink == 1) {
      Root = conditional(0x1010, 0x1020);
      Root.Cond = local(2);
    } else if (Sink == 2) {
      Root = assign(0x1010, 3, 0);
      Root.Val = HighExpr::makeBinop(
          NdOp::INT_ADD, HighExpr::makeCall("effect", 0x2000, {local(2)}),
          HighExpr::makeConst(1, 8));
    } else if (Sink == 3) {
      Root = assign(0x1010, 3, 0);
      Root.Val = HighExpr::makeLoad(local(2), NdType::makeInt(8),
                                    NdMemoryOrdering::Acquire);
    } else if (Sink == 4) {
      Root.Kind = StmtKind::Store;
      Root.RetVal.reset();
      Root.StoreAddr = local(2);
      Root.StoreVal = HighExpr::makeConst(1, 8);
    }
    F.Body.push_back(Root);
    F.Body.push_back(result(0x1020, HighExpr::makeConst(73, 8)));
    eliminateUnusedValues(F.Body);
    EXPECT_EQ(F.Body.size(), 6U);
    if (Sink == 1)
      expectUniqueGotoTargets(F);
  }
}

TEST(HighControlFlowSemantics,
     SharedExpressionDAGKeepsOnlyObservableDefinitions) {
  for (bool Live : {false, true}) {
    SCOPED_TRACE(Live);
    HighFunc F;
    F.Body = {assign(0x1000, 1, 3), assign(0x1004, 2, 5)};
    ExprPtr Shared = local(1);
    for (unsigned I = 0; I < 128; ++I)
      Shared = HighExpr::makeBinop(NdOp::INT_ADD, Shared, local(2));
    for (unsigned I = 0; I < 256; ++I) {
      auto S = assign(0x1010 + I * 4, 3 + I, 0);
      S.Val = Shared;
      F.Body.push_back(std::move(S));
    }
    F.Body.push_back(
        result(0x2000, Live ? local(258) : HighExpr::makeConst(73, 8)));
    const auto Expected = Live ? 643U : 73U;
    EXPECT_EQ(execute(F, 0), Expected);
    eliminateUnusedValues(F.Body);
    EXPECT_EQ(execute(F, 0), Expected);
    EXPECT_EQ(F.Body.size(), Live ? 4U : 1U);
  }
}

TEST(HighControlFlowSemantics,
     SharedExpressionEffectsSurviveInEveryAssignment) {
  for (unsigned Effect = 0; Effect < 4; ++Effect) {
    SCOPED_TRACE(Effect);
    ExprPtr Shared;
    if (Effect == 0)
      Shared = HighExpr::makeCall("effect", 0x3000, {local(1)});
    else {
      Shared = HighExpr::makeLoad(local(1), NdType::makeInt(8));
      if (Effect == 1)
        Shared->MemoryOrdering = NdMemoryOrdering::Acquire;
      else if (Effect == 2)
        Shared->MemoryAddressSpace = NdMemoryAddressSpace::X86FS;
      else
        Shared->Kind = ExprKind::Store;
    }
    for (unsigned I = 0; I < 32; ++I)
      Shared =
          HighExpr::makeBinop(NdOp::INT_ADD, Shared, HighExpr::makeConst(1, 8));
    HighFunc F;
    F.Body.push_back(assign(0x1000, 1, 0x4000));
    for (unsigned I = 0; I < 32; ++I) {
      auto S = assign(0x1010 + I * 4, 2 + I, 0);
      S.Val = Shared;
      F.Body.push_back(std::move(S));
    }
    F.Body.push_back(result(0x2000, HighExpr::makeConst(73, 8)));
    eliminateUnusedValues(F.Body);
    ASSERT_EQ(F.Body.size(), 34U);
    for (size_t I = 1; I < 33; ++I)
      EXPECT_EQ(F.Body[I].Val, Shared);
  }
}

TEST(HighControlFlowSemantics, SharedLiveRHSFollowsEveryBranchDefinition) {
  for (bool Reverse : {false, true}) {
    SCOPED_TRACE(Reverse);
    HighFunc F;
    F.Body = {assign(0x1000, 1, 7), assign(0x1004, 2, 11)};
    HighStmt Branch;
    Branch.Kind = StmtKind::IfElse;
    Branch.Cond = local(0);
    auto A = assign(0x1010, 3, 0);
    A.Val = local(1);
    auto B = assign(0x1020, 3, 0);
    B.Val = local(2);
    if (Reverse)
      std::swap(A, B);
    Branch.Body = {A};
    Branch.ElseBody = {B};
    F.Body.push_back(Branch);
    ExprPtr Shared = HighExpr::makeBinop(NdOp::INT_ADD, local(3), local(3));
    auto Dead = assign(0x1030, 4, 0);
    Dead.Val = Shared;
    F.Body.push_back(Dead);
    F.Body.push_back(result(0x1040, Shared));
    eliminateUnusedValues(F.Body);
    ASSERT_EQ(F.Body.size(), 4U);
    for (uint64_t Input : {0U, 1U})
      EXPECT_EQ(execute(F, Input), (bool(Input) != Reverse) ? 14U : 22U);
  }
}

TEST(HighControlFlowSemantics,
     ObservableRootsKeepInputsAndClassifySharedChildren) {
  for (bool InnerRead : {false, true}) {
    for (bool Reverse : {false, true}) {
      for (unsigned Effect = 0; Effect < 3; ++Effect) {
        SCOPED_TRACE(InnerRead);
        SCOPED_TRACE(Reverse);
        SCOPED_TRACE(Effect);
        ExprPtr Shared = HighExpr::makeBinop(
            NdOp::INT_ADD,
            InnerRead ? HighExpr::makeLoad(local(1), NdType::makeInt(8))
                      : local(1),
            local(2));
        ExprPtr Observable;
        if (Effect == 0) {
          Observable = HighExpr::makeCall("", InvalidVA, {Shared});
          Observable->IsIndirectCall = true;
          Observable->IndirectTarget = local(3);
        } else {
          Observable = HighExpr::makeBinop(NdOp::INT_ADD, Shared, local(3));
          if (Effect == 1)
            Observable = HighExpr::makeLoad(Observable, NdType::makeInt(8));
          else
            Observable->MemoryOrdering = NdMemoryOrdering::Acquire;
        }
        auto Outer = assign(0x1010, 4, 0);
        Outer.Val = Observable;
        auto Inner = assign(0x1020, 5, 0);
        Inner.Val = Shared;
        HighFunc F;
        F.Body = {assign(0x1000, 1, 0x4000),
                  assign(0x1004, 2, 8),
                  assign(0x1008, 3, 0x5000),
                  Reverse ? Inner : Outer,
                  Reverse ? Outer : Inner,
                  result(0x1030, HighExpr::makeConst(73, 8))};
        eliminateUnusedValues(F.Body);
        ASSERT_EQ(F.Body.size(), InnerRead ? 6U : 5U);
        // Every input remains live through the observable root. Its pure
        // shared child does not acquire an effect from that parent, but a
        // child with its own read remains observable in either root order.
        for (size_t I = 0; I < 3; ++I)
          EXPECT_EQ(F.Body[I].Dst->Var.Id, int(I + 1));
        EXPECT_EQ(F.Body[InnerRead && Reverse ? 4 : 3].Val, Observable);
        if (InnerRead)
          EXPECT_EQ(F.Body[Reverse ? 3 : 4].Val, Shared);
      }
    }
  }
}

TEST(HighControlFlowSemantics, ExpressionCyclesPropagateEffectsBeforeDeletion) {
  for (bool Effect : {false, true}) {
    for (bool Reverse : {false, true}) {
      SCOPED_TRACE(Effect);
      SCOPED_TRACE(Reverse);
      ExprPtr A = HighExpr::makeBinop(NdOp::INT_ADD, HighExpr::makeConst(0, 8),
                                      local(1));
      ExprPtr B =
          HighExpr::makeBinop(NdOp::INT_ADD, A,
                              Effect ? HighExpr::makeCall("effect", 0x3000, {})
                                     : HighExpr::makeConst(1, 8));
      A->Operands[0] = B;
      auto First = assign(0x1010, 2, 0);
      First.Val = Reverse ? B : A;
      auto Second = assign(0x1020, 3, 0);
      Second.Val = Reverse ? A : B;
      HighFunc F;
      F.Body = {assign(0x1000, 1, 7), First, Second,
                result(0x1030, HighExpr::makeConst(73, 8))};
      eliminateUnusedValues(F.Body);
      EXPECT_EQ(F.Body.size(), Effect ? 4U : 1U);
      // The synthetic cycle tests traversal, not ownership of cyclic IR.
      A->Operands.clear();
      B->Operands.clear();
    }
  }
}

TEST(HighControlFlowSemantics, RemovingNestedAssignmentsRechecksTheirParent) {
  for (unsigned Body = 0; Body < 3; ++Body) {
    for (bool Effect : {false, true}) {
      SCOPED_TRACE(Body);
      SCOPED_TRACE(Effect);
      auto Parent = assign(0x1010, 2, 0);
      Parent.Val =
          Effect ? HighExpr::makeCall("effect", 0x3000, {local(1)}) : local(1);
      auto *Children = Body == 0   ? &Parent.Body
                       : Body == 1 ? &Parent.ElseBody
                                   : &Parent.DefaultBody;
      Children->push_back(assign(0x1014, 3, 11));
      HighFunc F;
      F.Body = {assign(0x1000, 1, 7), Parent,
                result(0x1020, HighExpr::makeConst(73, 8))};
      eliminateUnusedValues(F.Body);
      EXPECT_EQ(F.Body.size(), Effect ? 3U : 1U);
    }
  }
}

MedFunc extensionConditionFunction(Arch Architecture, uint16_t FirstWidth,
                                   uint16_t SecondWidth, uint64_t Compared) {
  const auto &TRI = getTargetRegInfo(Architecture);
  MedFunc M;
  M.Entry = 0x1000;
  M.Name = "extension_condition_widths";
  M.ReturnType = NdType::makeInt(8, false);
  auto P = machineValue(0, Architecture);
  P.Kind = MedVar::Param;
  P.Size = 1;
  P.RegOff = TRI.IntParamRegs[0];
  M.Params = {P};
  auto Frame = machineValue(20, Architecture);
  Frame.Kind = MedVar::Reg;
  Frame.RegOff = TRI.StackPointer;
  M.Blocks.resize(5);
  for (int I = 0; I < 5; ++I) {
    M.Blocks[I].Id = I;
    M.Blocks[I].StartAddr = 0x1000 + I * 0x100;
    M.Blocks[I].EndAddr = M.Blocks[I].StartAddr + 0x40;
  }
  M.Blocks[0].Ops.push_back(
      operation(NdOp::STORE, 0x1000, {}, {Frame, MedVar::makeConst(0, 8)}));
  for (int I = 0; I < 2; ++I) {
    auto &Check = M.Blocks[I * 2];
    auto Extended = machineValue(1 + I * 2, Architecture);
    Extended.Size = I == 0 ? FirstWidth : SecondWidth;
    auto Condition = machineValue(2 + I * 2, Architecture);
    Condition.Size = 1;
    Check.Succs = {I * 2 + 1, I * 2 + 2};
    if (I)
      Check.Preds = {0, 1};
    Check.Ops.push_back(
        operation(NdOp::INT_SEXT, Check.StartAddr + 4, Extended, {P}));
    Check.Ops.push_back(
        operation(NdOp::INT_NOTEQUAL, Check.StartAddr + 8, Condition,
                  {Extended, MedVar::makeConst(Compared, Extended.Size)}));
    Check.Ops.push_back(
        operation(NdOp::COND_BR, Check.StartAddr + 12, {},
                  {MedVar::makeConst(Check.StartAddr + 0x200, 8), Condition}));
    auto &Body = M.Blocks[I * 2 + 1];
    Body.Preds = {I * 2};
    Body.Succs = {I * 2 + 2};
    Body.Ops.push_back(operation(NdOp::STORE, Body.StartAddr, {},
                                 {Frame, MedVar::makeConst(I + 1, 8)}));
    Body.Ops.push_back(
        operation(NdOp::BRANCH, Body.StartAddr + 4, {},
                  {MedVar::makeConst(Body.StartAddr + 0x100, 8)}));
  }
  auto R = machineValue(10, Architecture);
  R.Kind = MedVar::Reg;
  R.RegOff = TRI.IntReturnReg;
  auto &Exit = M.Blocks[4];
  Exit.Preds = {2, 3};
  Exit.Ops = {operation(NdOp::LOAD, 0x1400, R, {Frame}),
              operation(NdOp::RETURN, 0x1404, {}, {R})};
  return M;
}

TEST(HighControlFlowSemantics, ExtensionWidthsKeepConditionsDistinct) {
  for (Arch Architecture : {Arch::X64, Arch::AArch64})
    for (auto [FirstWidth, SecondWidth] :
         {std::pair<uint16_t, uint16_t>{2, 4}, {4, 8}, {2, 8}, {4, 4}})
      for (bool Reverse : {false, true}) {
        if (Reverse)
          std::swap(FirstWidth, SecondWidth);
        const uint64_t Compared =
            llvm::APInt::getAllOnes(std::min(FirstWidth, SecondWidth) * 8)
                .getZExtValue();
        auto F = MedToHighConverter().convert(
            extensionConditionFunction(Architecture, FirstWidth, SecondWidth,
                                       Compared),
            Architecture);
        for (unsigned Input = 0; Input < 256; ++Input) {
          SCOPED_TRACE(static_cast<int>(Architecture));
          SCOPED_TRACE(FirstWidth);
          SCOPED_TRACE(SecondWidth);
          SCOPED_TRACE(Input);
          const llvm::APInt Value(8, Input);
          uint64_t Expected =
              Value.sext(FirstWidth * 8).getZExtValue() == Compared ? 1 : 0;
          if (Value.sext(SecondWidth * 8).getZExtValue() == Compared)
            Expected = 2;
          EXPECT_EQ(execute(F, Input), Expected);
        }
      }
}

TEST(HighControlFlowSemantics, StructuralEqualityIncludesExpressionWidth) {
  auto Value = HighExpr::makeConst(0xff, 1);
  auto First = HighExpr::makeUnary(NdOp::INT_SEXT, Value);
  auto Second = HighExpr::makeUnary(NdOp::INT_SEXT, Value);
  First->Type = NdType::makeInt(4);
  Second->Type = NdType::makeInt(4);
  EXPECT_TRUE(First->structuralEq(*Second));
  Second->Type = NdType::makeInt(8);
  EXPECT_FALSE(First->structuralEq(*Second));
  EXPECT_FALSE(HighExpr::makeConst(0xff, 1)->structuralEq(
      *HighExpr::makeConst(0xff, 4)));
}

TEST(HighControlFlowSemantics, TypedViewsStillReferenceTheirVariable) {
  for (auto Cleanup : {elimConsecutiveDeadStores, postRenameCleanup})
    for (bool HasType : {false, true}) {
      HighFunc F;
      auto View = local(1);
      View->Var.Size = 4;
      View->Type = HasType ? NdType::makeInt(4) : nullptr;
      auto Update = assign(0x1004, 1, 0);
      Update.Val =
          HighExpr::makeBinop(NdOp::INT_ADD, View, HighExpr::makeConst(9, 4));
      F.Body = {assign(0x1000, 1, 7), Update, result(0x1008, local(1))};
      ASSERT_EQ(execute(F, 0), 16u);
      Cleanup(F.Body);
      EXPECT_NO_THROW({ EXPECT_EQ(execute(F, 0), 16u); });
    }
}

TEST(HighControlFlowSemantics, IndirectCallTargetReceivesRegisterRename) {
  MedVar Receiver;
  Receiver.Kind = MedVar::Reg;
  Receiver.Id = 31;
  Receiver.SSAVer = 2;
  Receiver.Size = 8;
  Receiver.RegOff = 0;

  HighStmt Definition;
  Definition.Kind = StmtKind::Assign;
  Definition.Addr = 0x1000;
  Definition.Dst = HighExpr::makeVar(Receiver);
  Definition.Val = HighExpr::makeCall("acquire", 0x1000, {});

  HighStmt Use;
  Use.Kind = StmtKind::Call;
  Use.Addr = 0x1004;
  Use.CallExpr =
      HighExpr::makeCall("indirect", 0x1004, {HighExpr::makeVar(Receiver)});
  Use.CallExpr->IsIndirectCall = true;
  Use.CallExpr->IndirectTarget = HighExpr::makeVar(Receiver);

  HighFunc F;
  F.Body = {Definition, Use};
  renameVars(F.Body);

  ASSERT_EQ(F.Body[0].Dst->Kind, ExprKind::Var);
  const auto &Renamed = F.Body[0].Dst->Var;
  EXPECT_EQ(Renamed.SSAVer, 0);
  ASSERT_EQ(F.Body[1].CallExpr->Operands[0]->Kind, ExprKind::Var);
  ASSERT_EQ(F.Body[1].CallExpr->IndirectTarget->Kind, ExprKind::Var);
  EXPECT_EQ(F.Body[1].CallExpr->Operands[0]->Var, Renamed);
  EXPECT_EQ(F.Body[1].CallExpr->IndirectTarget->Var, Renamed);
}

TEST(HighControlFlowSemantics, IndirectCallTargetIsLiveAfterRenameCleanup) {
  HighStmt Use;
  Use.Kind = StmtKind::Call;
  Use.Addr = 0x1004;
  Use.CallExpr = HighExpr::makeCall("indirect", 0x1004, {});
  Use.CallExpr->IsIndirectCall = true;
  Use.CallExpr->IndirectTarget = local(8);

  HighFunc F;
  F.Body = {assign(0x1000, 8, 0x1234), Use};
  postRenameCleanup(F.Body);

  ASSERT_EQ(F.Body.size(), 2u);
  ASSERT_EQ(F.Body[0].Dst->Kind, ExprKind::Var);
  ASSERT_EQ(F.Body[1].CallExpr->IndirectTarget->Kind, ExprKind::Var);
  EXPECT_EQ(F.Body[0].Dst->Var, F.Body[1].CallExpr->IndirectTarget->Var);
}

// Preserve the CFG while varying the presence of compiler-generated edge
// statements. Their source address is not a valid loop exit identity.
TEST(HighControlFlowSemantics, ConditionalLoopExitExecutesUnlabeledEdgeCopies) {
  for (bool Unlabeled : {false, true}) {
    HighFunc F;
    F.Entry = 0x1000;
    auto Add = assign(0x1100, 1, 0);
    Add.Val =
        HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(3, 8));
    auto Decrement = assign(0x1104, 0, 0);
    Decrement.Val =
        HighExpr::makeBinop(NdOp::INT_SUB, local(0), HighExpr::makeConst(1, 8));
    auto Latch = conditional(0x1108, 0x1100);
    Latch.Body.front().Addr = 0;
    auto Copy = assign(Unlabeled ? 0 : 0x1200, 2, 0);
    Copy.Val = local(1);
    Copy.IsPhiCopy = true;
    F.Body = {assign(0x1000, 1, 0),    Add, Decrement, Latch, Copy,
              result(0x1204, local(2))};
    MedFunc Med;
    Med.Entry = F.Entry;
    Med.Blocks.resize(3);
    for (int I = 0; I < 3; ++I) {
      Med.Blocks[I].Id = I;
      Med.Blocks[I].StartAddr = 0x1000 + I * 0x100;
    }
    Med.Blocks[0].Succs = {1};
    Med.Blocks[1].Succs = {1, 2};
    for (const auto &S : F.Body) {
      if (!S.Addr)
        continue;
      MedOp Op;
      Op.Addr = S.Addr;
      Med.Blocks[(S.Addr - 0x1000) / 0x100].Ops.push_back(Op);
    }
    for (unsigned Count = 1; Count <= 8; ++Count)
      ASSERT_EQ(execute(F, Count, true), Count * 3u);
    detectAndConvertLoops(F, {}, Med, false);
    for (unsigned Count = 1; Count <= 8; ++Count) {
      SCOPED_TRACE(Unlabeled);
      EXPECT_EQ(execute(F, Count, true), Count * 3u);
    }
    walkStmts(F.Body, [&](const HighStmt &S) {
      if (S.Kind == StmtKind::Goto) {
        EXPECT_NE(S.GotoTarget, 0u);
        EXPECT_NE(S.GotoTarget, InvalidVA);
      }
    });
  }
}

TEST(HighControlFlowSemantics, LoopHeaderHasOneEntryForExternalBackedges) {
  HighFunc F;
  F.Entry = 0x1000;
  auto Split = conditional(0x1104, 0x1300);
  Split.Body.front().Addr = 0;
  auto Latch = conditional(0x1200, 0x1100);
  Latch.Body.front().Addr = 0;
  F.Body = {assign(0x1000, 1, 0),
            assign(0x1100, 1, 7),
            Split,
            Latch,
            jump(0x1204, 0x1400),
            jump(0x1300, 0x1100),
            result(0x1400, local(1))};
  MedFunc Med;
  Med.Entry = F.Entry;
  Med.Blocks.resize(5);
  for (int I = 0; I < 5; ++I) {
    Med.Blocks[I].Id = I;
    Med.Blocks[I].StartAddr = 0x1000 + I * 0x100;
  }
  Med.Blocks[0].Succs = {1};
  Med.Blocks[1].Succs = {2, 3};
  Med.Blocks[2].Succs = {1, 4};
  Med.Blocks[3].Succs = {1};
  for (const auto &S : F.Body) {
    MedOp Op;
    Op.Addr = S.Addr;
    Med.Blocks[(S.Addr - 0x1000) / 0x100].Ops.push_back(Op);
  }
  ASSERT_TRUE(buildHighSourceFlowGraph(F).Diagnostics.Complete);
  detectAndConvertLoops(F, {}, Med, false);
  size_t Entries = 0, Loops = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    Entries += S.Addr == 0x1100;
    Loops += S.Kind == StmtKind::While;
  });
  EXPECT_EQ(Loops, 1u);
  EXPECT_EQ(Entries, 1u);
  const auto Graph = buildHighSourceFlowGraph(F);
  for (const auto &Item : Graph.Diagnostics.Items)
    ADD_FAILURE() << Item.Reason << " at " << Item.RelatedAddress;
  EXPECT_TRUE(Graph.Diagnostics.Complete);
}

TEST(HighControlFlowSemantics, LoopExitRequiresExactContinuationIdentity) {
  HighFunc F;
  F.Entry = 0x1000;
  auto Exit = conditional(0x1104, 0x1300);
  Exit.Body.front().Addr = 0;
  F.Body = {assign(0x1000, 1, 0),
            assign(0x1100, 1, 7),
            Exit,
            assign(0x1200, 0, 1),
            jump(0x1204, 0x1100),
            result(0x1308, HighExpr::makeConst(99, 8)),
            result(0x1300, HighExpr::makeConst(42, 8))};
  MedFunc Med;
  Med.Entry = F.Entry;
  Med.Blocks.resize(5);
  for (int I = 0; I < 5; ++I)
    Med.Blocks[I].Id = I;
  const int Owners[] = {0, 1, 1, 2, 2, 3, 4};
  for (size_t I = 0; I < F.Body.size(); ++I) {
    auto &Block = Med.Blocks[Owners[I]];
    if (!Block.StartAddr)
      Block.StartAddr = F.Body[I].Addr;
    MedOp Op;
    Op.Addr = F.Body[I].Addr;
    Block.Ops.push_back(Op);
  }
  Med.Blocks[0].Succs = {1};
  Med.Blocks[1].Succs = {2, 4};
  Med.Blocks[2].Succs = {1};
  for (unsigned Input : {0, 1, 19})
    ASSERT_EQ(execute(F, Input, true), 42u);
  detectAndConvertLoops(F, {}, Med, false);
  for (unsigned Input : {0, 1, 19})
    EXPECT_EQ(execute(F, Input, true), 42u);
}

TEST(HighControlFlowSemantics, LoopHeaderTestKeepsItsOwnExit) {
  // A search: `v = 3; H: if (v == 0) goto Miss; if (v == x) goto Hit;
  // v = v - 1; goto H; Hit: return v + 100; Miss: return 99;` The header
  // test exits to Miss, not to what follows the loop; hoisting it into
  // `while (v != 0)` would send a failed search into the hit path
  // (MiMakeIoRangePermanent read the NULL node's fields this way).
  HighFunc F;
  F.Entry = 0x1000;
  auto MissTest = conditional(0x1100, 0x1300);
  MissTest.Body.front().Addr = 0;
  MissTest.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(1), HighExpr::makeConst(0, 8));
  auto HitTest = conditional(0x1104, 0x1200);
  HitTest.Body.front().Addr = 0;
  HitTest.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(1), local(0));
  auto Step = assign(0x1108, 1, 0);
  Step.Val =
      HighExpr::makeBinop(NdOp::INT_SUB, local(1), HighExpr::makeConst(1, 8));
  F.Body = {assign(0x1000, 1, 3),
            MissTest,
            HitTest,
            Step,
            jump(0x110c, 0x1100),
            result(0x1200, HighExpr::makeBinop(NdOp::INT_ADD, local(1),
                                               HighExpr::makeConst(100, 8))),
            result(0x1300, HighExpr::makeConst(99, 8))};
  MedFunc Med;
  Med.Entry = F.Entry;
  Med.Blocks.resize(6);
  for (int I = 0; I < 6; ++I)
    Med.Blocks[I].Id = I;
  const int Owners[] = {0, 1, 2, 5, 5, 3, 4};
  for (size_t I = 0; I < F.Body.size(); ++I) {
    auto &Block = Med.Blocks[Owners[I]];
    if (!Block.StartAddr)
      Block.StartAddr = F.Body[I].Addr;
    MedOp Op;
    Op.Addr = F.Body[I].Addr;
    Block.Ops.push_back(Op);
  }
  Med.Blocks[0].Succs = {1};
  Med.Blocks[1].Succs = {2, 4};
  Med.Blocks[2].Succs = {3, 5};
  Med.Blocks[5].Succs = {1};
  auto Expected = [](uint64_t X) -> uint64_t {
    return X >= 1 && X <= 3 ? X + 100 : 99;
  };
  for (uint64_t X : {0, 1, 2, 3, 5})
    ASSERT_EQ(execute(F, X, true), Expected(X));
  detectAndConvertLoops(F, {}, Med, false);
  for (uint64_t X : {0, 1, 2, 3, 5}) {
    SCOPED_TRACE(X);
    EXPECT_EQ(execute(F, X, true), Expected(X));
  }
}

TEST(HighControlFlowSemantics, OuterLoopTransfersKeepTheirNestedLoopScope) {
  HighFunc F;
  F.Entry = 0x1000;
  HighStmt Inner;
  Inner.Kind = StmtKind::While;
  Inner.Addr = 0x1104;
  Inner.Cond = HighExpr::makeConst(1, 1);
  Inner.Body = {jump(0x1108, 0x1300)};
  F.Body = {assign(0x1000, 1, 0), assign(0x1100, 1, 7), Inner,
            jump(0x1200, 0x1100), result(0x1300, local(1))};
  MedFunc Med;
  Med.Entry = F.Entry;
  Med.Blocks.resize(4);
  for (int I = 0; I < 4; ++I) {
    Med.Blocks[I].Id = I;
    Med.Blocks[I].StartAddr = 0x1000 + I * 0x100;
  }
  Med.Blocks[0].Succs = {1};
  Med.Blocks[1].Succs = {2, 3};
  Med.Blocks[2].Succs = {1};
  walkStmts(F.Body, [&](const HighStmt &S) {
    MedOp Op;
    Op.Addr = S.Addr;
    Med.Blocks[(S.Addr - 0x1000) / 0x100].Ops.push_back(Op);
  });
  ASSERT_EQ(execute(F, 0, true), 7u);
  detectAndConvertLoops(F, {}, Med, false);
  EXPECT_EQ(execute(F, 0, true), 7u);
  size_t Transfers = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    Transfers += S.Kind == StmtKind::Goto && S.GotoTarget == 0x1300;
  });
  EXPECT_EQ(Transfers, 1u);
}
} // namespace

TEST(HighControlFlowSemantics, FrameChecksDoNotPublishTemporaryAddresses) {
  constexpr Arch Architecture = Arch::X64;
  const auto &TRI = getTargetRegInfo(Architecture);
  ASSERT_FALSE(TRI.CalleeSaveRegs.empty());
  MedFunc M;
  M.Entry = 0x1000;
  M.Name = "store_entry_value";
  M.FrameSize = 64;
  M.ReturnType = NdType::makeInt(8, false);
  auto Saved = machineValue(0, Architecture);
  Saved.Kind = MedVar::Reg;
  Saved.RegOff = *TRI.CalleeSaveRegs.begin();
  Saved.SSAVer = 0;
  const auto Slot = MedVar::makeConst(0x8000, 8);
  M.Blocks.resize(1);
  auto &B = M.Blocks.front();
  B.Id = 0;
  B.StartAddr = M.Entry;
  B.EndAddr = M.Entry + 8;
  B.Ops = {operation(NdOp::STORE, M.Entry, {}, {Slot, Saved}),
           operation(NdOp::RETURN, M.Entry + 4, {}, {Saved})};

  size_t AddressClones = 0;
  MedToHighConverter Converter;
  Converter.setExpressionCloneObserver(
      [&](const ExprPtr &From, const ExprPtr &) {
        if (From->Kind == ExprKind::Const && From->ConstVal == Slot.ConstVal)
          ++AddressClones;
      });
  const auto High = Converter.convert(M, Architecture);
  size_t Stores = 0;
  walkStmts(High.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Store && S.StoreAddr &&
        S.StoreAddr->Kind == ExprKind::Const &&
        S.StoreAddr->ConstVal == Slot.ConstVal)
      ++Stores;
  });
  EXPECT_EQ(Stores, 1u);
  EXPECT_EQ(AddressClones, 0u);
}

TEST(HighControlFlowSemantics,
     CalleeSavedComputedValuesRemainObservableMemoryWrites) {
  for (Arch Architecture : {Arch::AArch64, Arch::X64, Arch::ARM, Arch::X86}) {
    const auto &TRI = getTargetRegInfo(Architecture);
    ASSERT_FALSE(TRI.CalleeSaveRegs.empty());
    std::vector<uint64_t> Registers(TRI.CalleeSaveRegs.begin(),
                                    TRI.CalleeSaveRegs.end());
    for (unsigned Index : {7U, 8U, 15U})
      if (Index < TRI.VecRegCount)
        Registers.push_back(TRI.VecRegBase + Index * TRI.VecRegStride);
    for (bool Computed : {false, true})
      for (uint64_t Register : Registers) {
        SCOPED_TRACE(static_cast<int>(Architecture));
        SCOPED_TRACE(Register);
        MedFunc M;
        M.Entry = 0x1000;
        M.Name = "saved_register_is_not_a_dead_store";
        M.FrameSize = 64;
        M.ReturnType = NdType::makeInt(TRI.PointerSize, false);
        auto Input = machineValue(0, Architecture);
        Input.Kind = MedVar::Param;
        Input.Size = TRI.PointerSize;
        if (Computed)
          M.Params = {Input};
        auto Saved = machineValue(Computed ? 1 : 0, Architecture);
        Saved.Kind = MedVar::Reg;
        Saved.RegOff = Register;
        Saved.SSAVer = Computed ? 1 : 0;
        Saved.Size = TRI.PointerSize;
        auto Loaded = machineValue(2, Architecture);
        auto Sum = machineValue(3, Architecture);
        Loaded.Size = Sum.Size = TRI.PointerSize;
        Sum.Kind = MedVar::Reg;
        Sum.RegOff = TRI.IntReturnReg;
        Sum.SSAVer = 1;
        auto C = [&](uint64_t V) {
          return MedVar::makeConst(V, TRI.PointerSize);
        };
        M.Blocks.resize(1);
        auto &B = M.Blocks.front();
        B.Id = 0;
        B.StartAddr = 0x1000;
        B.EndAddr = 0x1014;
        B.Ops = {operation(NdOp::INT_ADD, 0x1000, Saved, {Input, C(1)}),
                 operation(NdOp::STORE, 0x1004, {}, {C(0x8000), Saved}),
                 operation(NdOp::LOAD, 0x1008, Loaded, {C(0x8000)}),
                 operation(NdOp::INT_ADD, 0x100c, Sum, {Loaded, Saved}),
                 operation(NdOp::RETURN, 0x1010, {}, {Sum})};
        if (!Computed)
          B.Ops.erase(B.Ops.begin());
        MedToHighConverter Converter;
        const auto High = Converter.convert(M, Architecture);
        size_t Stores = 0;
        walkStmts(High.Body, [&](const HighStmt &S) {
          Stores += S.Kind == StmtKind::Store;
        });
        EXPECT_EQ(Stores, 1U);
        for (uint64_t Value : {0U, 1U, 17U, 65536U})
          EXPECT_EQ(execute(High, Value), (Value + unsigned(Computed)) * 2);
      }
  }
}

TEST(HighControlFlowSemantics, JumpTableSuccessorsKeepCallsStoresAndPhiEdges) {
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    for (bool Reverse : {false, true}) {
      SCOPED_TRACE(static_cast<int>(Architecture));
      SCOPED_TRACE(Reverse);
      MedFunc M;
      M.Entry = 0x1000;
      M.Name = "dispatch_effects";
      M.ReturnType = NdType::makeInt(8, false);
      auto Input = machineValue(0, Architecture);
      Input.Kind = MedVar::Param;
      Input.RegOff = getTargetRegInfo(Architecture).IntParamRegs[0];
      M.Params = {Input};
      auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
      M.Blocks.resize(4);
      for (int I = 0; I < 4; ++I) {
        M.Blocks[I].Id = I;
        M.Blocks[I].StartAddr = 0x1000 + I * 0x100;
        M.Blocks[I].EndAddr = M.Blocks[I].StartAddr + 0x20;
      }
      M.Blocks[0].Succs = {1, 2};
      M.Blocks[0].Ops = {operation(NdOp::INDIR_BR, 0x1000, {}, {Input})};
      M.SwitchSelectorPlans[{0x1000, 0}] = {};
      M.SwitchSelectorPlans[{0x1000, 0}].Selector = Input;
      M.SwitchSelectorPlans[{0x1000, 0}].ResultSize = 8;
      auto First = machineValue(1, Architecture);
      auto Second = machineValue(2, Architecture);
      First.Kind = Second.Kind = MedVar::Reg;
      First.RegOff = Second.RegOff =
          getTargetRegInfo(Architecture).IntReturnReg;
      First.SSAVer = 1;
      Second.SSAVer = 2;
      for (int I = 1; I < 3; ++I) {
        auto &B = M.Blocks[I];
        B.Preds = {0};
        B.Succs = {3};
        auto Incoming = machineValue(10 + I, Architecture);
        B.Phis = {{Incoming, {{0, C(I == 1 ? 17 : 23)}}}};
        auto Call =
            operation(NdOp::CALL, B.StartAddr + 4, I == 1 ? First : Second,
                      {C(0x2000), C(0), C(0x8000)});
        auto Hint = std::make_shared<SourceCallTypeHint>();
        Hint->TargetAddress = 0x2000;
        Hint->Signature.ReturnType = M.ReturnType;
        Hint->Signature.Parameters = {
            {"unused", M.ReturnType, {}},
            {"address", NdType::makePtr(M.ReturnType), {}}};
        std::string Diagnostic;
        ASSERT_TRUE(assignDarwinScalarSourceABI(Hint->Signature, Architecture,
                                                Diagnostic))
            << Diagnostic;
        Call.SourceCallHint = Hint;
        B.Ops = {operation(NdOp::STORE, B.StartAddr, {}, {C(0x8000), Incoming}),
                 Call,
                 operation(NdOp::BRANCH, B.StartAddr + 8, {}, {C(0x1300)})};
      }
      auto Joined = machineValue(3, Architecture);
      auto Return = machineValue(4, Architecture);
      Return.Kind = MedVar::Reg;
      Return.RegOff = getTargetRegInfo(Architecture).IntReturnReg;
      Return.SSAVer = 3;
      M.Blocks[3].Preds = {1, 2};
      M.Blocks[3].Phis = {{Joined, {{1, First}, {2, Second}}}};
      M.Blocks[3].Ops = {
          operation(NdOp::INT_ADD, 0x1300, Return, {Joined, C(100)}),
          operation(NdOp::RETURN, 0x1304, {}, {Return})};
      if (Reverse) {
        std::swap(M.Blocks[1], M.Blocks[2]);
        auto Remap = [](int Id) { return Id == 1 ? 2 : Id == 2 ? 1 : Id; };
        for (auto &B : M.Blocks) {
          B.Id = Remap(B.Id);
          for (auto &Id : B.Preds)
            Id = Remap(Id);
          for (auto &Id : B.Succs)
            Id = Remap(Id);
          for (auto &Phi : B.Phis)
            for (auto &[Id, Value] : Phi.Args)
              Id = Remap(Id);
        }
      }
      JumpTable Table;
      Table.InsnAddr = 0x1000;
      Table.Targets = {0x1100, 0x1200, 0x1100};
      Table.CaseLabels = {0, 1, 2};
      const std::map<va_t, std::string> Names{{0x2000, "observe"}};
      MedToHighConverter Converter;
      M.JumpTables = {Table};
      Converter.setFuncNames(&Names);
      const auto High = Converter.convert(M, Architecture);
      unsigned Stores = 0, Calls = 0;
      walkStmts(High.Body, [&](const HighStmt &S) {
        Stores += S.Kind == StmtKind::Store;
        forEachExpr(S, [&](const ExprPtr &E) {
          if (E->Kind == ExprKind::Call) {
            ++Calls;
            EXPECT_EQ(E->Operands.size(), 2U);
            EXPECT_TRUE(E->SourceCallHint);
          }
        });
      });
      // A successor's tail may be copied to each case that jumps to it, and
      // every copy keeps its store and its call.
      EXPECT_GE(Stores, 2U);
      EXPECT_EQ(Calls, Stores);
      EXPECT_TRUE(buildHighSourceFlowGraph(High).Diagnostics.Complete);
      for (unsigned Selector : {0U, 1U, 2U}) {
        SCOPED_TRACE(Selector);
        EXPECT_NO_THROW(EXPECT_EQ(execute(High, Selector, true),
                                  Selector == 1 ? 123U : 117U));
      }
    }
  }
}

TEST(HighControlFlowSemantics, JumpTableLoopEdgesPreserveParallelPhiSnapshots) {
  for (auto Architecture : {Arch::AArch64, Arch::X64})
    for (bool Reverse : {false, true}) {
      auto Med = loopFunction(Architecture, true, Reverse);
      auto &Loop = Med.Blocks[1];
      auto &Terminator = Loop.Ops.back();
      auto Selector = Terminator.Inputs[1];
      Terminator.Opcode = NdOp::INDIR_BR;
      Terminator.Inputs[0] = Selector;
      Terminator.NumInputs = 1;
      Med.SwitchSelectorPlans[{Terminator.Addr, Loop.Id}] = {};
      Med.SwitchSelectorPlans[{Terminator.Addr, Loop.Id}].Selector = Selector;
      Med.SwitchSelectorPlans[{Terminator.Addr, Loop.Id}].ResultSize =
          Selector.Size;
      JumpTable Table;
      Table.InsnAddr = Terminator.Addr;
      Table.Targets = {0x1200, 0x1100};
      Table.CaseLabels = {0, 1};
      MedToHighConverter Converter;
      Med.JumpTables = {Table};
      const auto High = Converter.convert(Med, Architecture);
      EXPECT_TRUE(buildHighSourceFlowGraph(High).Diagnostics.Complete);
      for (unsigned Count = 1; Count <= 8; ++Count) {
        SCOPED_TRACE(Count);
        EXPECT_NO_THROW(
            EXPECT_EQ(execute(High, Count, true), Count % 2 ? 102U : 201U));
      }
      // The loop successor's PHIs cannot be assigned to some other case if
      // its dispatch edge is missing. Incomplete metadata stays unsupported.
      Table.Targets[1] = 0x1200;
      Med.JumpTables = {Table};
      const auto Incomplete = Converter.convert(Med, Architecture);
      EXPECT_FALSE(buildHighSourceFlowGraph(Incomplete).Diagnostics.Complete);
    }
}

TEST(HighControlFlowSemantics, ChainFoldKeepsALoadADeeperTestReads) {
  // `if (c) { t1 = *base; r = t1; t2 = t1[4]; if (t2 == 7) { t3 = t1[12];
  // if (t3 == 7) { work; goto Join; } else r = t1; } else r = t1; } else
  // r = z; elseWork; Join:` folds into one chained test only when nothing
  // but the substituted work reads a folded value.  The deeper test, the kept
  // copy and the skipped arms read t1.
  auto Store = [](va_t Address, uint64_t Slot, ExprPtr Value) {
    HighStmt S;
    S.Kind = StmtKind::Store;
    S.Addr = Address;
    S.StoreAddr = HighExpr::makeConst(Slot, 8);
    S.StoreVal = std::move(Value);
    return S;
  };
  auto Load = [](ExprPtr Address) {
    return HighExpr::makeLoad(std::move(Address), NdType::makeInt(8));
  };
  auto Field = [&](uint64_t Offset) {
    return Load(HighExpr::makeBinop(NdOp::INT_ADD, local(1),
                                    HighExpr::makeConst(Offset, 8)));
  };
  auto Define = [](va_t Address, int Id, ExprPtr Value, bool Phi = false) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Addr = Address;
    S.Dst = local(Id);
    S.Val = std::move(Value);
    S.IsPhiCopy = Phi;
    return S;
  };
  auto Test = [](va_t Address, ExprPtr Cond, std::vector<HighStmt> Body,
                 std::vector<HighStmt> Else) {
    HighStmt S;
    S.Kind = StmtKind::IfElse;
    S.Addr = Address;
    S.Cond = std::move(Cond);
    S.Body = std::move(Body);
    S.ElseBody = std::move(Else);
    return S;
  };
  auto IsSeven = [](int Id) {
    return HighExpr::makeBinop(NdOp::INT_EQUAL, local(Id),
                               HighExpr::makeConst(7, 8));
  };
  HighStmt Deeper = Test(0x1020, IsSeven(3),
                         {Store(0x1024, 0x300, HighExpr::makeConst(1, 8)),
                          Store(0x1026, 0x308, local(4)), jump(0x1028, 0x1050)},
                         {Define(0x1020, 5, local(1), true)});
  HighStmt First =
      Test(0x1018, IsSeven(2), {Define(0x101c, 3, Field(12)), Deeper},
           {Define(0x1018, 5, local(1), true)});
  HighStmt Outer =
      Test(0x100c,
           HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(0),
                               HighExpr::makeConst(0, 8)),
           {Define(0x1010, 1, Load(HighExpr::makeConst(0x100, 8))),
            Define(0x1010, 4, local(1)), Define(0x1014, 2, Field(4)), First},
           {Define(0x100c, 5, local(6), true)});
  HighFunc F;
  F.Body = {Store(0x1000, 0x100, HighExpr::makeConst(0x200, 8)),
            Store(0x1004, 0x204, HighExpr::makeConst(7, 8)),
            Store(0x1008, 0x20c, local(0)),
            Define(0x100a, 6, HighExpr::makeConst(0, 8)),
            Outer,
            Store(0x1040, 0x300,
                  HighExpr::makeBinop(NdOp::INT_ADD, local(5),
                                      HighExpr::makeConst(2, 8))),
            result(0x1050, Load(HighExpr::makeConst(0x300, 8)))};
  auto Expected = [](uint64_t Input) -> uint64_t {
    return Input == 0 ? 2 : Input == 7 ? 1 : 0x202;
  };
  for (uint64_t Input : {uint64_t{0}, uint64_t{5}, uint64_t{7}})
    ASSERT_EQ(execute(F, Input), Expected(Input));
  structureIfElse(F, 10);
  for (uint64_t Input : {uint64_t{0}, uint64_t{5}, uint64_t{7}})
    EXPECT_EQ(execute(F, Input), Expected(Input));
}

TEST(HighControlFlowSemantics, CopyOnlyThenArmReadAfterItsListStays) {
  // `if (c) { if (x == 5) r = x; else work; } out = r + 2;` - the then-arm is
  // only a copy, but the statement after the enclosing if reads it.
  auto Store = [](va_t Address, uint64_t Slot, ExprPtr Value) {
    HighStmt S;
    S.Kind = StmtKind::Store;
    S.Addr = Address;
    S.StoreAddr = HighExpr::makeConst(Slot, 8);
    S.StoreVal = std::move(Value);
    return S;
  };
  auto Copy = assign(0x1010, 5, 0);
  Copy.Val = local(0);
  Copy.IsPhiCopy = true;
  HighStmt Inner;
  Inner.Kind = StmtKind::IfElse;
  Inner.Addr = 0x1008;
  Inner.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(5, 8));
  Inner.Body = {Copy};
  Inner.ElseBody = {Store(0x1014, 0x310, HighExpr::makeConst(1, 8))};
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Addr = 0x1004;
  Outer.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(0),
                                   HighExpr::makeConst(0, 8));
  Outer.Body = {Inner};
  HighFunc F;
  F.Body = {assign(0x1000, 5, 0), Outer,
            Store(0x1020, 0x300,
                  HighExpr::makeBinop(NdOp::INT_ADD, local(5),
                                      HighExpr::makeConst(2, 8))),
            result(0x1024, HighExpr::makeLoad(HighExpr::makeConst(0x300, 8),
                                              NdType::makeInt(8)))};
  for (uint64_t Input : {uint64_t{0}, uint64_t{3}, uint64_t{5}})
    ASSERT_EQ(execute(F, Input), Input == 5 ? 7u : 2u);
  structureIfElse(F, 10);
  for (uint64_t Input : {uint64_t{0}, uint64_t{3}, uint64_t{5}})
    EXPECT_EQ(execute(F, Input), Input == 5 ? 7u : 2u);
}

TEST(HighControlFlowSemantics, SkipInvertKeepsAnElseArmThatDoesWork) {
  // In a try body, `if (c) goto L; else { work; goto J; } fall; L: ...` is not
  // a skip over `fall`: the else arm never reaches it. Rewriting the pair as
  // `if (!c) { fall }` would drop the else arm's work.
  auto Store = [](va_t Address, uint64_t Slot, uint64_t Value) {
    HighStmt S;
    S.Kind = StmtKind::Store;
    S.Addr = Address;
    S.StoreAddr = HighExpr::makeConst(Slot, 8);
    S.StoreVal = HighExpr::makeConst(Value, 8);
    return S;
  };
  HighStmt Check;
  Check.Kind = StmtKind::IfElse;
  Check.Addr = 0x100c;
  Check.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(0),
                                   HighExpr::makeConst(0, 8));
  Check.Body = {jump(0x100c, 0x1020)};
  Check.ElseBody = {Store(0x1010, 0x300, 7), jump(0x1014, 0x1030)};
  HighStmt Try;
  Try.Kind = StmtKind::SEHTry;
  Try.Addr = 0x100c;
  Try.Body = {Check, Store(0x1018, 0x308, 1), Store(0x1020, 0x310, 2),
              jump(0x1028, 0x1030)};
  HighFunc F;
  F.Body = {Try, result(0x1030, HighExpr::makeConst(0, 8))};
  invertSkipGotos(F);
  bool ElseWork = false;
  walkStmts(F.Body, [&](const HighStmt &S) {
    ElseWork |= S.Kind == StmtKind::Store && S.StoreAddr &&
                S.StoreAddr->Kind == ExprKind::Const &&
                S.StoreAddr->ConstVal == 0x300;
  });
  EXPECT_TRUE(ElseWork);
}

TEST(HighControlFlowSemantics, SkipInvertKeepsTheSkipPathCopies) {
  // In a try body, `if (c) { r = x; goto L; } work; L: out = r;` sets r only
  // on the skip path. `if (!c) { work }` alone would lose that copy.
  auto Store = [](va_t Address, uint64_t Slot, ExprPtr Value) {
    HighStmt S;
    S.Kind = StmtKind::Store;
    S.Addr = Address;
    S.StoreAddr = HighExpr::makeConst(Slot, 8);
    S.StoreVal = std::move(Value);
    return S;
  };
  auto Copy = assign(0x100c, 5, 0);
  Copy.Val = local(1);
  Copy.IsPhiCopy = true;
  HighStmt Skip;
  Skip.Kind = StmtKind::If;
  Skip.Addr = 0x100c;
  Skip.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(0),
                                  HighExpr::makeConst(0, 8));
  Skip.Body = {Copy, jump(0x100c, 0x1020)};
  HighStmt Try;
  Try.Kind = StmtKind::SEHTry;
  Try.Addr = 0x1008;
  Try.Body = {assign(0x1008, 5, 3), Skip,
              Store(0x1018, 0x308, HighExpr::makeConst(1, 8)),
              Store(0x1020, 0x300, local(5))};
  HighFunc F;
  F.Body = {assign(0x1000, 1, 9), Try,
            result(0x1030, HighExpr::makeConst(0, 8))};
  invertSkipGotos(F);
  bool SkipCopy = false;
  walkStmts(F.Body, [&](const HighStmt &S) {
    SkipCopy |= S.Kind == StmtKind::Assign && S.Dst && S.Val &&
                S.Dst->Kind == ExprKind::Var && S.Dst->Var.Id == 5 &&
                S.Val->Kind == ExprKind::Var && S.Val->Var.Id == 1;
  });
  EXPECT_TRUE(SkipCopy);
}

TEST(HighControlFlowSemantics, DefinitionLaidOutAfterItsUseIsStillBuilt) {
  // The entry jumps to the block that defines t1, which jumps back to an
  // earlier block that uses t1 once: block order is not dominance order, as
  // in a loop entered at its bottom test.
  for (auto Architecture : {Arch::AArch64, Arch::X64}) {
    MedFunc F;
    F.Entry = 0x1000;
    F.Name = "late_definition";
    F.ReturnType = NdType::makeInt(8, false);
    auto Input = machineValue(0, Architecture);
    Input.Kind = MedVar::Param;
    Input.RegOff = getTargetRegInfo(Architecture).IntParamRegs[0];
    F.Params = {Input};
    auto T1 = machineValue(1, Architecture), T2 = machineValue(2, Architecture);
    auto T3 = machineValue(3, Architecture);
    auto Value = machineValue(4, Architecture);
    auto Return = machineValue(5, Architecture);
    Return.Kind = MedVar::Reg;
    Return.RegOff = getTargetRegInfo(Architecture).IntReturnReg;
    F.Blocks.resize(3);
    for (int I = 0; I < 3; ++I) {
      F.Blocks[I].Id = I;
      F.Blocks[I].StartAddr = 0x1000 + I * 0x100;
      F.Blocks[I].EndAddr = F.Blocks[I].StartAddr + 0x40;
    }
    F.Blocks[0].Succs = {2};
    F.Blocks[0].Ops = {
        operation(NdOp::BRANCH, 0x1000, {}, {MedVar::makeConst(0x1200, 8)})};
    auto &Use = F.Blocks[1];
    Use.Preds = {2};
    Use.Ops = {
        operation(NdOp::INT_ADD, 0x1100, T2, {T1, MedVar::makeConst(2, 8)}),
        operation(NdOp::STORE, 0x1104, {}, {T2, MedVar::makeConst(7, 8)}),
        operation(NdOp::INT_ADD, 0x1108, T3, {Input, MedVar::makeConst(7, 8)}),
        operation(NdOp::LOAD, 0x110c, Value, {T3}),
        operation(NdOp::COPY, 0x1110, Return, {Value}),
        operation(NdOp::RETURN, 0x1114, {}, {Return})};
    auto &Def = F.Blocks[2];
    Def.Preds = {0};
    Def.Succs = {1};
    Def.Ops = {
        operation(NdOp::INT_ADD, 0x1200, T1, {Input, MedVar::makeConst(5, 8)}),
        operation(NdOp::BRANCH, 0x1204, {}, {MedVar::makeConst(0x1100, 8)})};
    const auto High = MedToHighConverter().convert(F, Architecture);
    // Every temporary the body reads has an assignment, or was inlined.
    std::set<VarKey> Defined, Read;
    walkStmts(High.Body, [&](const HighStmt &S) {
      if (S.Kind == StmtKind::Assign && S.Dst && S.Dst->Kind == ExprKind::Var)
        Defined.insert(varKey(S.Dst->Var));
      forEachRhsExpr(S, [&](const ExprPtr &E) {
        std::function<void(const HighExpr &)> Walk = [&](const HighExpr &N) {
          if (N.Kind == ExprKind::Var && N.Var.Kind == MedVar::Temp)
            Read.insert(varKey(N.Var));
          N.forEachChildExpr([&](const ExprPtr &C) { Walk(*C); });
        };
        if (E)
          Walk(*E);
      });
    });
    for (const VarKey &Key : Read)
      EXPECT_TRUE(Defined.count(Key)) << "t" << Key.first << "_" << Key.second;
  }
}

TEST(HighControlFlowSemantics, SummarizedCallKeepsArgumentsAfterAnUnknownSlot) {
  // The callee reads RCX, RDX, R8 and R9. An earlier call clobbered RCX, so
  // its value is unknown, but the other three are known: the call keeps all
  // four positions instead of stopping at the first.
  const auto &TRI = getTargetRegInfo(Arch::X64);
  MedFunc F;
  F.Entry = 0x1000;
  F.Name = "unknown_first_slot";
  F.ReturnType = NdType::makeInt(8, false);
  F.CC = CallingConv::Win64;
  auto Reg = [](int Id, int Version, uint64_t Offset) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.TheArch = Arch::X64;
    V.Id = Id;
    V.SSAVer = Version;
    V.Size = 8;
    V.RegOff = Offset;
    return V;
  };
  const MedVar Clobbered = Reg(11, 1, TRI.IntParamRegs[0]);
  const MedVar First = Reg(20, 1, TRI.IntReturnReg);
  const MedVar Second = Reg(20, 2, TRI.IntReturnReg);
  F.CallClobbers.push_back({Clobbered, 1, {}, 0});
  F.Blocks.resize(1);
  F.Blocks[0].Id = 0;
  F.Blocks[0].StartAddr = 0x1000;
  F.Blocks[0].EndAddr = 0x1040;
  MedOp Earlier =
      operation(NdOp::CALL, 0x1000, First, {MedVar::makeConst(0x2000, 8)});
  Earlier.CallSiteId = 1;
  MedOp Summarized = operation(
      NdOp::CALL, 0x1010, Second,
      {MedVar::makeConst(0x3000, 8), Clobbered, MedVar::makeConst(1, 8),
       MedVar::makeConst(2, 8), MedVar::makeConst(3, 8)});
  Summarized.CalleeRegisterArgs = 4;
  F.Blocks[0].Ops = {Earlier, Summarized,
                     operation(NdOp::RETURN, 0x1020, {}, {Second})};
  const auto High = MedToHighConverter().convert(F, Arch::X64);
  const HighExpr *Call = nullptr;
  walkStmts(High.Body, [&](const HighStmt &S) {
    forEachExpr(S, [&](const ExprPtr &E) {
      std::function<void(const HighExpr &)> Walk = [&](const HighExpr &N) {
        if (N.Kind == ExprKind::Call && N.CallAddr == 0x3000)
          Call = &N;
        N.forEachChildExpr([&](const ExprPtr &C) { Walk(*C); });
      };
      if (E)
        Walk(*E);
    });
  });
  ASSERT_NE(Call, nullptr);
  ASSERT_EQ(Call->Operands.size(), 4u);
  EXPECT_EQ(Call->Operands[0]->Kind, ExprKind::Undef);
  for (unsigned I = 1; I < 4; ++I) {
    ASSERT_EQ(Call->Operands[I]->Kind, ExprKind::Const);
    EXPECT_EQ(Call->Operands[I]->ConstVal, I);
  }
}

TEST(HighControlFlowSemantics,
     JoinDefaultCallStillRunsAfterAnArmWritingItsDest) {
  // `if (p) r = release(p); r = base_dtor(this); return r;` The arm falls
  // through, so the second call runs on both paths. Sinking it into an else
  // arm would drop it where the first call already wrote r.
  auto Call = [](const char *Target, ExprPtr Arg) {
    auto E = std::make_shared<HighExpr>();
    E->Kind = ExprKind::Call;
    E->CallTarget = Target;
    E->Operands = {std::move(Arg)};
    return E;
  };
  auto Release = assign(0x1008, 5, 0);
  Release.Val = Call("release", local(1));
  HighStmt Guard;
  Guard.Kind = StmtKind::If;
  Guard.Addr = 0x1004;
  Guard.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(1),
                                   HighExpr::makeConst(0, 8));
  Guard.Body = {Release};
  auto Base = assign(0x1010, 5, 0);
  Base.Val = Call("base_dtor", local(2));
  HighFunc F;
  F.Body = {assign(0x1000, 1, 9), Guard, Base, result(0x1018, local(5))};
  structureIfElse(F, 10);
  std::function<bool(const std::vector<HighStmt> &)> OnEveryPath =
      [&](const std::vector<HighStmt> &Body) {
        for (const HighStmt &S : Body) {
          if (S.Kind == StmtKind::Assign && S.Val &&
              S.Val->Kind == ExprKind::Call && S.Val->CallTarget == "base_dtor")
            return true;
          if (S.Kind == StmtKind::IfElse && OnEveryPath(S.Body) &&
              OnEveryPath(S.ElseBody))
            return true;
        }
        return false;
      };
  EXPECT_TRUE(OnEveryPath(F.Body));
}

TEST(HighControlFlowSemantics, JoinDefaultValueStaysAfterAnArmWritingItsDest) {
  // `if (c) r = x + 2; r = x + 1; return r;` returns x + 1 on both paths.
  auto Plus = [](uint64_t N) {
    return HighExpr::makeBinop(NdOp::INT_ADD, local(1),
                               HighExpr::makeConst(N, 8));
  };
  auto Arm = assign(0x1008, 5, 0);
  Arm.Val = Plus(2);
  HighStmt Guard;
  Guard.Kind = StmtKind::If;
  Guard.Addr = 0x1004;
  Guard.Cond = local(0);
  Guard.Body = {Arm};
  auto Default = assign(0x1010, 5, 0);
  Default.Val = Plus(1);
  HighFunc F;
  F.Body = {assign(0x1000, 1, 9), Guard, Default, result(0x1018, local(5))};
  structureIfElse(F, 10);
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(10));
  EXPECT_EQ(execute(F, 1), std::optional<uint64_t>(10));
}

namespace {
ExprPtr enteredLoopArgument() {
  MedVar V;
  V.Kind = MedVar::Param;
  V.Id = 0;
  V.Size = 8;
  V.TheArch = Arch::X64;
  return HighExpr::makeVar(V, NdType::makeInt(8, false));
}

HighFunc enteredLoopFunction(const char *Name) {
  HighFunc F;
  F.Name = Name;
  F.ReturnType = NdType::makeInt(8, false);
  F.Params = {{"arg0", NdType::makeInt(8, false)}};
  return F;
}

// Resolve exact nested entries using the source-flow authority, then execute
// the emitted C. The oracle values are independent of the rewritten layout.
void checkEnteredLoopExecution(const HighFunc &F,
                               llvm::ArrayRef<uint64_t> Expected) {
  const auto Flow = buildHighSourceFlowGraph(F);
  std::string Diagnostics;
  for (const auto &Item : Flow.Diagnostics.Items)
    Diagnostics += Item.Reason + "\n";
  ASSERT_TRUE(Flow.Diagnostics.Complete) << Diagnostics;

  std::string Source;
  llvm::raw_string_ostream SourceOS(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  ASSERT_TRUE(HighCEmitter().emit({F}, SourceOS, Options));
  SourceOS << "\nint main(void) {\n";
  for (size_t I = 0; I < Expected.size(); ++I)
    SourceOS << "  if (" << F.Name << "(" << I << ") != " << Expected[I]
             << ") return " << I + 1 << ";\n";
  SourceOS << "  return 0;\n}\n";
  SourceOS.flush();

#ifdef NEVERD_TEST_CLANG
  const std::string Compiler = NEVERD_TEST_CLANG;
#else
  const auto Found = llvm::sys::findProgramByName("clang");
  if (!Found)
    GTEST_SKIP() << "clang is required for the generated-C entry check";
  const std::string Compiler = *Found;
#endif
  llvm::SmallString<128> SourcePath, ExecutablePath, ErrorPath;
  ASSERT_FALSE(
      llvm::sys::fs::createTemporaryFile("neverd-loop-entry", "c", SourcePath));
  llvm::FileRemover RemoveSource(SourcePath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-loop-entry", "exe",
                                                  ExecutablePath));
  llvm::FileRemover RemoveExecutable(ExecutablePath);
  ASSERT_FALSE(llvm::sys::fs::createTemporaryFile("neverd-loop-entry", "err",
                                                  ErrorPath));
  llvm::FileRemover RemoveError(ErrorPath);
  std::error_code EC;
  {
    llvm::raw_fd_ostream OS(SourcePath, EC);
    ASSERT_FALSE(EC) << EC.message();
    OS << Source;
  }
  const std::optional<llvm::StringRef> Redirects[] = {
      std::nullopt, std::nullopt, ErrorPath.str()};
  for (llvm::StringRef Optimization : {"-O0", "-O2"}) {
    SCOPED_TRACE(Optimization.str());
    const llvm::SmallVector<llvm::StringRef, 12> Arguments{
        Compiler,
        "-std=c11",
        Optimization,
        "-D__fastcall=",
        "-Werror=return-type",
        SourcePath,
        "-o",
        ExecutablePath};
    // Cold Windows compiler/linker startup exceeded 30 seconds on the native
    // runner. Keep a bounded tool deadline and retain its process diagnostic.
    std::string CompileError;
    const int CompileResult = llvm::sys::ExecuteAndWait(
        Compiler, Arguments, std::nullopt, Redirects, 90, 0, &CompileError);
    auto Errors = llvm::MemoryBuffer::getFile(ErrorPath);
    ASSERT_EQ(CompileResult, 0)
        << Compiler << ": " << CompileError << "\n"
        << (Errors ? (*Errors)->getBuffer().str() : "no compiler diagnostic")
        << "\n"
        << Source;
    ASSERT_EQ(llvm::sys::ExecuteAndWait(ExecutablePath, {ExecutablePath},
                                        std::nullopt, {}, 10),
              0)
        << Source;
  }
}
} // namespace

TEST(HighControlFlowSemantics, HoistedExitKeepsEnteredChildGoto) {
  for (bool TestFirst : {true, false}) {
    SCOPED_TRACE(TestFirst ? "loop head test" : "loop tail test");
    auto F = enteredLoopFunction(TestFirst ? "entered_head_exit"
                                           : "entered_tail_exit");
    HighStmt Direct;
    Direct.Kind = StmtKind::If;
    Direct.Addr = 0x18;
    Direct.Cond = enteredLoopArgument();
    Direct.Body = {jump(0, 0x34)};
    HighStmt Exit;
    Exit.Kind = StmtKind::If;
    Exit.Addr = 0x30;
    Exit.Cond = local(2);
    Exit.Body = {jump(0x34, 0x60)};
    HighStmt Loop;
    Loop.Kind = StmtKind::While;
    Loop.Addr = 0x20;
    Loop.Body = {assign(0x40, 1, 7), assign(0x44, 2, 1)};
    Loop.Body.insert(TestFirst ? Loop.Body.begin() : Loop.Body.end(), Exit);
    F.Body = {assign(0x10, 1, 3), assign(0x14, 2, 0), Direct, Loop,
              result(0x60, local(1))};

    // A direct jump to the conditional's child bypasses its false condition
    // and returns 3. Ordinary entry runs the body and returns 7.
    checkEnteredLoopExecution(F, {7, 3});
    ASSERT_TRUE(hoistLoopExitTests(F.Body));
    checkEnteredLoopExecution(F, {7, 3});
  }
}

TEST(HighControlFlowSemantics, MovedLoopTailKeepsEnteredBreak) {
  auto F = enteredLoopFunction("entered_break");
  HighStmt Direct;
  Direct.Kind = StmtKind::If;
  Direct.Addr = 0x1c;
  Direct.Cond = enteredLoopArgument();
  Direct.Body = {jump(0, 0x34)};
  HighStmt Break;
  Break.Kind = StmtKind::Break;
  Break.Addr = 0x34;
  HighStmt Leave;
  Leave.Kind = StmtKind::If;
  Leave.Addr = 0x30;
  Leave.Cond = local(2);
  Leave.Body = {Break};
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Addr = 0x20;
  Loop.Body = {Leave, assign(0x40, 1, 7), assign(0x44, 2, 1)};
  auto Repeat = assign(0x18, 3, 0);
  Repeat.Val = HighExpr::makeBinop(NdOp::INT_EQUAL, enteredLoopArgument(),
                                   HighExpr::makeConst(2, 8));
  HighStmt Tail;
  Tail.Kind = StmtKind::If;
  Tail.Addr = 0x50;
  Tail.Cond = local(3);
  Tail.Body = {assign(0x54, 3, 0), jump(0x58, 0x40)};
  F.Body = {
      assign(0x10, 1, 3),    assign(0x14, 2, 0), Repeat, Direct, Loop, Tail,
      result(0x60, local(1))};

  // Inputs cover ordinary loop entry, a direct break, and a direct break
  // followed by one jump from the tail back into the loop body.
  checkEnteredLoopExecution(F, {7, 3, 7});
  ASSERT_TRUE(moveLoopTailsToTheirBreak(F.Body));
  checkEnteredLoopExecution(F, {7, 3, 7});
}

TEST(HighControlFlowSemantics, ConstantIncomingSurvivesTheJoinDefaultSink) {
  // `if (c) { r = 5; goto J; } r = x + 1; J: return r;` The arm's constant
  // is its join value; sinking the default must not overwrite it.
  auto Arm = assign(0x1008, 5, 5);
  HighStmt Guard;
  Guard.Kind = StmtKind::If;
  Guard.Addr = 0x1004;
  Guard.Cond = local(0);
  Guard.Body = {Arm, jump(0x100c, 0x1018)};
  auto Default = assign(0x1010, 5, 0);
  Default.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
  HighFunc F;
  F.Body = {assign(0x1000, 1, 9), Guard, Default, result(0x1018, local(5))};
  structureIfElse(F, 10);
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(10));
  EXPECT_EQ(execute(F, 1), std::optional<uint64_t>(5));
}

TEST(HighControlFlowSemantics, ConstantJoinDefaultSinksIntoEveryFallthrough) {
  // `if (c) { t = x + 1; if (t) { v = t + 7; goto J; } } v = 0; J: return v;`
  // Both fall-through paths take the constant; the jump carries its own.
  auto Plus = [](int Id, uint64_t N) {
    return HighExpr::makeBinop(NdOp::INT_ADD, local(Id),
                               HighExpr::makeConst(N, 8));
  };
  auto T = assign(0x1008, 2, 0);
  T.Val = Plus(1, 1);
  auto V = assign(0x1010, 5, 0);
  V.Val = Plus(2, 7);
  HighStmt Inner;
  Inner.Kind = StmtKind::If;
  Inner.Addr = 0x100c;
  Inner.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(2),
                                   HighExpr::makeConst(0, 8));
  Inner.Body = {V, jump(0x1014, 0x1020)};
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Addr = 0x1004;
  Outer.Cond = local(0);
  Outer.Body = {T, Inner};
  HighFunc F;
  F.Body = {assign(0x1000, 1, 9), Outer, assign(0x1018, 5, 0),
            result(0x1020, local(5))};
  structureIfElse(F, 10);
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(0));
  EXPECT_EQ(execute(F, 1), std::optional<uint64_t>(17));
  unsigned Gotos = 0;
  walkStmts(F.Body,
            [&](const HighStmt &S) { Gotos += S.Kind == StmtKind::Goto; });
  EXPECT_EQ(Gotos, 0u);
}

TEST(HighControlFlowSemantics, JoinDefaultCoversACopyOnlyInnerArm) {
  // `if (c) { t = c - 1; if (t) { v = t; goto J; } } v = 0; J: return v;`
  // The inner arm only copies, yet its else path still takes the default.
  auto T = assign(0x1008, 2, 0);
  T.Val =
      HighExpr::makeBinop(NdOp::INT_SUB, local(0), HighExpr::makeConst(1, 8));
  auto V = assign(0x1010, 5, 0);
  V.Val = local(2);
  HighStmt Inner;
  Inner.Kind = StmtKind::If;
  Inner.Addr = 0x100c;
  Inner.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(2),
                                   HighExpr::makeConst(0, 8));
  Inner.Body = {V, jump(0x1014, 0x1020)};
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Addr = 0x1004;
  Outer.Cond = local(0);
  Outer.Body = {T, Inner};
  HighFunc F;
  F.Body = {Outer, assign(0x1018, 5, 0), result(0x1020, local(5))};
  structureIfElse(F, 10);
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(0));
  EXPECT_EQ(execute(F, 1), std::optional<uint64_t>(0));
  EXPECT_EQ(execute(F, 2), std::optional<uint64_t>(1));
}

TEST(HighControlFlowSemantics, ConstantIncomingBesideARealOneKeepsItsValue) {
  // `if (c == 1) { v = x + 1; goto J; } else if (c == 2) { v = 5; goto J; }
  //  v = x + 7; J: return v;` Each jump carries its own value.
  auto Real = assign(0x1008, 5, 0);
  Real.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
  HighStmt Second;
  Second.Kind = StmtKind::If;
  Second.Addr = 0x1010;
  Second.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(2, 8));
  Second.Body = {assign(0x1014, 5, 5), jump(0x1018, 0x1030)};
  HighStmt First;
  First.Kind = StmtKind::IfElse;
  First.Addr = 0x1004;
  First.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(1, 8));
  First.Body = {Real, jump(0x100c, 0x1030)};
  First.ElseBody = {Second};
  auto Default = assign(0x1020, 5, 0);
  Default.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(7, 8));
  HighFunc F;
  F.Body = {assign(0x1000, 1, 9), First, Default, result(0x1030, local(5))};
  structureIfElse(F, 10);
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(16));
  EXPECT_EQ(execute(F, 1), std::optional<uint64_t>(10));
  EXPECT_EQ(execute(F, 2), std::optional<uint64_t>(5));
}

/// `w = 3; if (x) { v = w + 7; goto Join; } v = 5; return v + 1;
///  0x1040: return 99;`
HighFunc joinValueChain(va_t Join) {
  auto Arm = assign(0x1008, 5, 0);
  Arm.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(7, 8));
  HighStmt If;
  If.Kind = StmtKind::If;
  If.Addr = 0x1004;
  If.Cond = local(0);
  If.Body = {Arm, jump(0x100c, Join)};
  HighFunc F;
  F.Body = {assign(0x1000, 1, 3), If, assign(0x1030, 5, 5),
            result(0x1034, HighExpr::makeBinop(NdOp::INT_ADD, local(5),
                                               HighExpr::makeConst(1, 8))),
            result(0x1040, HighExpr::makeConst(99, 8))};
  return F;
}

TEST(HighControlFlowSemantics, JoinValueChainKeepsAJumpPastTheUse) {
  // The arm jumps past the use (MiResetAccessBitPteWorker skipped a
  // MiSetVaAgeList call this way); falling into the use would run it.
  for (bool Late : {false, true}) {
    SCOPED_TRACE(Late);
    HighFunc F = joinValueChain(0x1040);
    ASSERT_EQ(execute(F, 1), std::optional<uint64_t>(99));
    ASSERT_EQ(execute(F, 0), std::optional<uint64_t>(6));
    if (Late)
      invertSkipGotos(F);
    else
      structureIfElse(F, 10);
    EXPECT_EQ(execute(F, 1), std::optional<uint64_t>(99));
    EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(6));
  }
}

TEST(HighControlFlowSemantics, JoinValueChainFoldsAJumpToTheUse) {
  for (bool Late : {false, true}) {
    SCOPED_TRACE(Late);
    HighFunc F = joinValueChain(0x1034);
    ASSERT_EQ(execute(F, 1), std::optional<uint64_t>(11));
    ASSERT_EQ(execute(F, 0), std::optional<uint64_t>(6));
    if (Late)
      invertSkipGotos(F);
    else
      structureIfElse(F, 10);
    EXPECT_EQ(execute(F, 1), std::optional<uint64_t>(11));
    EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(6));
    if (Late)
      continue;
    bool HasGoto = false;
    walkStmts(F.Body,
              [&](const HighStmt &S) { HasGoto |= S.Kind == StmtKind::Goto; });
    EXPECT_FALSE(HasGoto) << "the jump to the use becomes fallthrough";
  }
}

TEST(HighControlFlowSemantics, ElseJumpPastTheNextStatementStays) {
  // `y = 7; z = 0; if (x != 0) { if (x == 1) y = 1; else if (x == 2) y = 2;
  // else goto T; z = 5; } T: return y + z;` The inner `else goto T` skips
  // `z = 5`; T is where the outer if falls through, not where this else arm
  // does.
  HighStmt Inner;
  Inner.Kind = StmtKind::IfElse;
  Inner.Addr = 0x1010;
  Inner.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(2, 8));
  Inner.Body = {assign(0x1014, 1, 2)};
  Inner.ElseBody = {jump(0x1018, 0x1100)};
  HighStmt Middle;
  Middle.Kind = StmtKind::IfElse;
  Middle.Addr = 0x1008;
  Middle.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(1, 8));
  Middle.Body = {assign(0x100c, 1, 1)};
  Middle.ElseBody = {Inner};
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Addr = 0x1004;
  Outer.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(0),
                                   HighExpr::makeConst(0, 8));
  Outer.Body = {Middle, assign(0x1020, 3, 5)};
  HighFunc F;
  F.Body = {
      assign(0x1000, 1, 7), assign(0x1002, 3, 0), Outer,
      result(0x1100, HighExpr::makeBinop(NdOp::INT_ADD, local(1), local(3)))};
  auto Expected = [](uint64_t X) -> uint64_t {
    return X == 0 ? 7 : X == 1 ? 6 : X == 2 ? 7 : 7;
  };
  for (uint64_t X : {0, 1, 2, 3})
    ASSERT_EQ(execute(F, X), Expected(X));
  HighFunc Late = F;
  structureIfElse(F, 10);
  invertSkipGotos(Late);
  for (uint64_t X : {0, 1, 2, 3}) {
    SCOPED_TRACE(X);
    EXPECT_EQ(execute(F, X), Expected(X));
    EXPECT_EQ(execute(Late, X), Expected(X));
  }
}

/// A store to the one memory slot the skip-over tests observe.
HighStmt storeSlot(va_t Address, ExprPtr Value) {
  HighStmt S;
  S.Kind = StmtKind::Store;
  S.Addr = Address;
  S.StoreAddr = HighExpr::makeConst(0x100, 8);
  S.StoreVal = std::move(Value);
  return S;
}

ExprPtr loadSlot() {
  return HighExpr::makeLoad(HighExpr::makeConst(0x100, 8), NdType::makeInt(8));
}

TEST(HighControlFlowSemantics,
     LateSkipRewritesPreserveSuccessiveAndSharedContinuations) {
  // Several candidates share one statement list. Moving an earlier range
  // shifts later joins; a jump from outside a range must still enter it.
  // Exercise both moving rewrites and removal of else-only fallthroughs.
  for (unsigned Shape : {0, 1, 2})
    for (bool Shared : {false, true}) {
      SCOPED_TRACE(Shape);
      SCOPED_TRACE(Shared);
      HighFunc F;
      F.Entry = 0x800;
      F.Body = {storeSlot(0x800, HighExpr::makeConst(0, 8))};
      auto TestBit = [](unsigned Bit) {
        return HighExpr::makeBinop(NdOp::INT_AND, local(0),
                                   HighExpr::makeConst(uint64_t{1} << Bit, 8));
      };
      auto Add = [](va_t Address, uint64_t Value) {
        return storeSlot(Address,
                         HighExpr::makeBinop(NdOp::INT_ADD, loadSlot(),
                                             HighExpr::makeConst(Value, 8)));
      };
      if (Shared) {
        HighStmt Entry;
        Entry.Kind = StmtKind::If;
        Entry.Addr = 0x804;
        Entry.Cond = TestBit(3);
        Entry.Body = {jump(0x808, Shape == 2 ? 0x1100 : 0x1110)};
        F.Body.push_back(std::move(Entry));
      }
      for (unsigned I = 0; I < 3; ++I) {
        const va_t Address = 0x1000 + I * 0x100;
        const va_t Next = Address + 0x100;
        HighStmt Guard;
        Guard.Kind = Shape == 2 ? StmtKind::IfElse : StmtKind::If;
        Guard.Addr = Address;
        Guard.Cond = TestBit(I);
        if (Shape == 0)
          Guard.Body = {jump(Address + 4, 0x2000)};
        else {
          Guard.Body = {Add(Address + 4, uint64_t{1} << I)};
          if (Shape == 1)
            Guard.Body.push_back(jump(Address + 8, Next));
          else
            Guard.ElseBody = {jump(Address + 8, Next)};
        }
        F.Body.push_back(std::move(Guard));
        if (Shape != 2) {
          F.Body.push_back(Add(Address + 0x10, uint64_t{8} << I));
          if (Shape == 0)
            F.Body.push_back(jump(Address + 0x14, Next));
        }
      }
      F.Body.push_back(result(0x1300, loadSlot()));
      F.Body.push_back(
          result(0x2000, HighExpr::makeBinop(NdOp::INT_ADD, loadSlot(),
                                             HighExpr::makeConst(100, 8))));
      std::vector<uint64_t> Expected;
      for (uint64_t Input = 0; Input < 16; ++Input) {
        const auto Value = execute(F, Input, /*RequireExactTargets=*/true);
        ASSERT_TRUE(Value.has_value());
        Expected.push_back(*Value);
      }
      invertSkipGotos(F);
      for (uint64_t Input = 0; Input < Expected.size(); ++Input)
        EXPECT_EQ(execute(F, Input, /*RequireExactTargets=*/true),
                  Expected[Input])
            << Input;
    }
}

TEST(HighControlFlowSemantics, StoreThroughAnAliasKeepsAFieldRetest) {
  // p = q = 0x100; p->f = 1; t = p->f; v = 0;
  // if (t) { q->f = x; if (p->f) v = 7; }  return v;
  // The store through q may change p->f, so `t` does not imply the second
  // test; a call that may write memory is the same case.
  auto PointerTo = [](int Id) {
    return HighExpr::makeBinop(NdOp::INT_ADD, local(Id),
                               HighExpr::makeConst(8, 8));
  };
  auto LoadP = [&] {
    return HighExpr::makeLoad(PointerTo(5), NdType::makeInt(8));
  };
  auto Store = [](va_t Address, ExprPtr Pointer, ExprPtr Value) {
    HighStmt S;
    S.Kind = StmtKind::Store;
    S.Addr = Address;
    S.StoreAddr = std::move(Pointer);
    S.StoreVal = std::move(Value);
    return S;
  };
  auto Field = assign(0x100c, 2, 0);
  Field.Val = LoadP();
  HighStmt Retest;
  Retest.Kind = StmtKind::If;
  Retest.Addr = 0x101c;
  Retest.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, LoadP(),
                                    HighExpr::makeConst(0, 8));
  Retest.Body = {assign(0x1020, 1, 7)};
  HighStmt Guard;
  Guard.Kind = StmtKind::If;
  Guard.Addr = 0x1014;
  Guard.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(2),
                                   HighExpr::makeConst(0, 8));
  Guard.Body = {Store(0x1018, PointerTo(6), local(0)), Retest};
  HighFunc F;
  F.Entry = 0x1000;
  F.Body = {assign(0x1000, 5, 0x100),
            assign(0x1004, 6, 0x100),
            Store(0x1008, PointerTo(5), HighExpr::makeConst(1, 8)),
            Field,
            assign(0x1010, 1, 0),
            Guard,
            result(0x1030, local(1))};
  auto Expected = [](uint64_t X) -> uint64_t { return X ? 7 : 0; };
  for (uint64_t X : {0, 1})
    ASSERT_EQ(execute(F, X), Expected(X));
  invertSkipGotos(F);
  for (uint64_t X : {0, 1})
    EXPECT_EQ(execute(F, X), Expected(X)) << X;
}

TEST(HighControlFlowSemantics, SkipOverWorkStaysOnTheOuterElsePath) {
  // `*m = 0; w = 0; if (x != 0) { if (x == 2) { w = 1; goto J; } } else
  // { w = 3; } *m = 7; J: return *m + w;` The outer else runs into the store
  // too; moving it under the inner test would skip it there.
  HighStmt Inner;
  Inner.Kind = StmtKind::If;
  Inner.Addr = 0x100c;
  Inner.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(2, 8));
  Inner.Body = {assign(0x1010, 1, 1), jump(0x1014, 0x1100)};
  HighStmt Outer;
  Outer.Kind = StmtKind::IfElse;
  Outer.Addr = 0x1004;
  Outer.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(0),
                                   HighExpr::makeConst(0, 8));
  Outer.Body = {Inner};
  Outer.ElseBody = {assign(0x1008, 1, 3)};
  HighFunc F;
  F.Body = {
      storeSlot(0x0ff0, HighExpr::makeConst(0, 8)), assign(0x1000, 1, 0), Outer,
      storeSlot(0x1020, HighExpr::makeConst(7, 8)),
      result(0x1100, HighExpr::makeBinop(NdOp::INT_ADD, loadSlot(), local(1)))};
  auto Expected = [](uint64_t X) -> uint64_t {
    return X == 0 ? 10 : X == 2 ? 1 : 7;
  };
  for (uint64_t X : {0, 1, 2, 3})
    ASSERT_EQ(execute(F, X), Expected(X));
  HighFunc Late = F;
  structureIfElse(F, 10);
  invertSkipGotos(Late);
  for (uint64_t X : {0, 1, 2, 3}) {
    SCOPED_TRACE(X);
    EXPECT_EQ(execute(F, X), Expected(X));
    EXPECT_EQ(execute(Late, X), Expected(X));
  }
}

TEST(HighControlFlowSemantics, ScopedCopiesPreserveBothSharedExitValues) {
  // Structuring duplicates a shared tail. Each arm has its own copy of
  // the statement, but the expression graph is still shared.
  auto Sum = HighExpr::makeBinop(NdOp::INT_ADD, local(3), local(3));
  auto Tail = result(0x1020, HighExpr::makeBinop(NdOp::INT_ADD, Sum, Sum));
  auto Arm = [&](int Id, uint64_t Value) {
    auto Copy = assign(0x1014, 3, 0);
    Copy.Val = local(Id);
    return std::vector<HighStmt>{assign(0x1010, Id, Value), Copy, Tail};
  };
  HighStmt Split;
  Split.Kind = StmtKind::IfElse;
  Split.Cond = local(0);
  Split.Body = Arm(1, 9);
  Split.ElseBody = Arm(2, 17);
  HighFunc F;
  F.Body = {Split};
  scopedCopyPropagation(F.Body);
  EXPECT_EQ(execute(F, 1), 36u);
  EXPECT_EQ(execute(F, 0), 68u);
  const auto &Args = F.Body.front().Body.back().RetVal->Operands;
  EXPECT_EQ(Args[0], Args[1]);
  EXPECT_EQ(Sum->Operands.front()->Var.Id, 3);
}

TEST(HighControlFlowSemantics, ScopedLoopAliasDoesNotRewriteAnOutsideCall) {
  auto Reg = [](int Id) {
    auto V = local(Id);
    V->Var.Kind = MedVar::Reg;
    V->Var.RegOff = x86reg::RAX;
    return V;
  };
  auto Alias = assign(0x1010, 0, 0);
  Alias.Dst = Reg(2);
  Alias.Val = Reg(1);
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr = HighExpr::makeCall("observe", 0x2000, {Reg(2)});
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Cond = local(0);
  Loop.Body = {Alias, Call};
  std::vector<HighStmt> Body{Loop, Call};
  eliminateLoopAliases(Body);
  EXPECT_EQ(Body[0].Body.back().CallExpr->Operands.front()->Var.Id, 1);
  EXPECT_EQ(Body[1].CallExpr->Operands.front()->Var.Id, 2);
}

TEST(HighControlFlowSemantics, PredicateChainLoadsBeforeTheDeeperTest) {
  // The middle guard does not use the load, but a deeper guard and the
  // work it selects both do. Moving the load into the work tests stale data.
  HighStmt Last;
  Last.Kind = StmtKind::If;
  Last.Addr = 0x1010;
  Last.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(1), HighExpr::makeConst(2, 8));
  Last.Body = {storeSlot(0x1014, local(1)), jump(0x1018, 0x1100)};
  HighStmt Middle;
  Middle.Kind = StmtKind::IfElse;
  Middle.Addr = 0x100c;
  Middle.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(0),
                                    HighExpr::makeConst(1, 8));
  Middle.Body = {Last};
  auto Skip = assign(0x101c, 4, 0);
  Skip.Val = local(0);
  Middle.ElseBody = {Skip};
  auto Load = assign(0x1008, 1, 0);
  Load.Val = loadSlot();
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Cond = local(0);
  Outer.Addr = 0x1004;
  Outer.Body = {Load, Middle};
  HighFunc F;
  F.Body = {storeSlot(0x0ff0, local(0)), assign(0x1000, 1, 0), Outer,
            storeSlot(0x1020, HighExpr::makeConst(9, 8)),
            result(0x1100, loadSlot())};
  for (uint64_t X : {0, 1, 2, 3})
    ASSERT_EQ(execute(F, X), X == 2 ? 2u : 9u);
  structureIfElse(F, 10);
  for (uint64_t X : {0, 1, 2, 3}) {
    SCOPED_TRACE(X);
    EXPECT_EQ(execute(F, X), X == 2 ? 2u : 9u);
  }
}

TEST(HighControlFlowSemantics, PredicateChainKeepsItsPrefixPath) {
  // `*m = 0; w = 0; if (x != 0) { w = 5; if (x == 2) { *m = w + 1; goto J; } }
  // *m = w + 100; J: return *m;` When x != 0 fails the inner test, `w = 5`
  // still ran before the else work; `if (x != 0 && x == 2)` would skip it.
  auto Plus = [](uint64_t N) {
    return HighExpr::makeBinop(NdOp::INT_ADD, local(1),
                               HighExpr::makeConst(N, 8));
  };
  HighStmt Inner;
  Inner.Kind = StmtKind::If;
  Inner.Addr = 0x100c;
  Inner.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(2, 8));
  Inner.Body = {storeSlot(0x1010, Plus(1)), jump(0x1014, 0x1100)};
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Addr = 0x1004;
  Outer.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(0),
                                   HighExpr::makeConst(0, 8));
  Outer.Body = {assign(0x1008, 1, 5), Inner};
  HighFunc F;
  F.Body = {storeSlot(0x0ff0, HighExpr::makeConst(0, 8)), assign(0x1000, 1, 0),
            Outer, storeSlot(0x1020, Plus(100)), result(0x1100, loadSlot())};
  auto Expected = [](uint64_t X) -> uint64_t {
    return X == 0 ? 100 : X == 2 ? 6 : 105;
  };
  for (uint64_t X : {0, 1, 2, 3})
    ASSERT_EQ(execute(F, X), Expected(X));
  HighFunc Late = F;
  structureIfElse(F, 10);
  invertSkipGotos(Late);
  for (uint64_t X : {0, 1, 2, 3}) {
    SCOPED_TRACE(X);
    EXPECT_EQ(execute(F, X), Expected(X));
    EXPECT_EQ(execute(Late, X), Expected(X));
  }
}

TEST(HighControlFlowSemantics, JoinJumpStillSkipsWorkBeforeTheDefault) {
  // `if (c) { v = x + 1; goto J; } w = 7; v = x + 3; J: return v + w;`
  // The jump skips `w = 7`; sinking the default must not make it fall into
  // that work (KsepShimDatabaseTime's error log ran on its success path).
  auto Plus = [](uint64_t N) {
    return HighExpr::makeBinop(NdOp::INT_ADD, local(1),
                               HighExpr::makeConst(N, 8));
  };
  auto Incoming = assign(0x1008, 5, 0);
  Incoming.Val = Plus(1);
  HighStmt If;
  If.Kind = StmtKind::If;
  If.Addr = 0x1004;
  If.Cond = local(0);
  If.Body = {Incoming, jump(0x100c, 0x1040)};
  auto Work = assign(0x1010, 3, 0);
  Work.Val = HighExpr::makeConst(7, 8);
  auto Default = assign(0x1030, 5, 0);
  Default.Val = Plus(3);
  HighFunc F;
  F.Body = {
      assign(0x1000, 1, 9),
      assign(0x1002, 3, 1),
      If,
      Work,
      Default,
      result(0x1040, HighExpr::makeBinop(NdOp::INT_ADD, local(5), local(3)))};
  HighFunc Late = F;
  structureIfElse(F, 10);
  EXPECT_EQ(execute(F, 1), std::optional<uint64_t>(11));
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(19));
  sinkJoinDefaultsLate(Late);
  EXPECT_EQ(execute(Late, 1), std::optional<uint64_t>(11));
  EXPECT_EQ(execute(Late, 0), std::optional<uint64_t>(19));
}

TEST(HighControlFlowSemantics, JoinDefaultKeepsValuesOfAnArmWithTwoJumps) {
  // `if (c) { if (d) { v = a; goto J; } x = 1; v = b; goto J; }
  //  v = def; J: return v;` Either the sink leaves this alone or every
  // path keeps its value.
  auto Plus = [](uint64_t N) {
    return HighExpr::makeBinop(NdOp::INT_ADD, local(1),
                               HighExpr::makeConst(N, 8));
  };
  auto A = assign(0x1010, 5, 0);
  A.Val = Plus(1);
  HighStmt Inner;
  Inner.Kind = StmtKind::If;
  Inner.Addr = 0x100c;
  Inner.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(2, 8));
  Inner.Body = {A, jump(0x1014, 0x1040)};
  auto B = assign(0x101c, 5, 0);
  B.Val = Plus(2);
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Addr = 0x1004;
  Outer.Cond = local(0);
  Outer.Body = {Inner, assign(0x1018, 3, 1), B, jump(0x1020, 0x1040)};
  auto Default = assign(0x1030, 5, 0);
  Default.Val = Plus(3);
  HighFunc F;
  F.Body = {assign(0x1000, 1, 9), Outer, Default, result(0x1040, local(5))};
  HighFunc Late = F;
  structureIfElse(F, 10);
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(12));
  EXPECT_EQ(execute(F, 1), std::optional<uint64_t>(11));
  EXPECT_EQ(execute(F, 2), std::optional<uint64_t>(10));
  // The late entry point runs the same sink on the same shape.
  sinkJoinDefaultsLate(Late);
  EXPECT_EQ(execute(Late, 0), std::optional<uint64_t>(12));
  EXPECT_EQ(execute(Late, 1), std::optional<uint64_t>(11));
  EXPECT_EQ(execute(Late, 2), std::optional<uint64_t>(10));
}

TEST(HighControlFlowSemantics, IndirectCallTargetKeepsItsConditionTemporary) {
  // t1 = *slot; if (t1) return t1(); return 0;
  // The call target reads t1 as well, so t1 cannot fold into the condition.
  auto Load = assign(0x1000, 1, 0);
  Load.Val =
      HighExpr::makeLoad(HighExpr::makeConst(0x100, 8), NdType::makeInt(8));
  auto Call = HighExpr::makeCall("", 0, {});
  Call->IndirectTarget = local(1);
  Call->Type = NdType::makeInt(8);
  HighStmt Test;
  Test.Kind = StmtKind::If;
  Test.Addr = 0x1004;
  Test.Cond = local(1);
  Test.Body = {result(0x1008, Call)};
  std::vector<HighStmt> Body = {Load, Test,
                                result(0x100c, HighExpr::makeConst(0, 8))};
  reduceSingleUseGotos(Body);
  bool Assigned = false;
  walkStmts(Body, [&](const HighStmt &S) {
    Assigned |= S.Kind == StmtKind::Assign && S.Dst && S.Dst->Var.Id == 1;
  });
  EXPECT_TRUE(Assigned);
}

TEST(HighControlFlowSemantics, NestedIfMergeKeepsAnEnteredPrefix) {
  // if (t0) { t1 = *slot; if (t1) { *out = 7; if (t3) goto reload; } }
  // The back edge re-enters the load, so folding it into `t0 && *slot`
  // would drop the label and skip the inner test on re-entry.
  const auto Slot = HighExpr::makeConst(0x100, 8);
  auto Reload = assign(0x1008, 1, 0);
  Reload.Val = HighExpr::makeLoad(Slot, NdType::makeInt(8));
  HighStmt Keep;
  Keep.Kind = StmtKind::Store;
  Keep.Addr = 0x1010;
  Keep.StoreAddr = HighExpr::makeConst(0x200, 8);
  Keep.StoreVal = HighExpr::makeConst(7, 8);
  HighStmt Again;
  Again.Kind = StmtKind::If;
  Again.Addr = 0x1014;
  Again.Cond = local(3);
  Again.Body = {jump(0, 0x1008)};
  HighStmt Inner;
  Inner.Kind = StmtKind::If;
  Inner.Addr = 0x100c;
  Inner.Cond = local(1);
  Inner.Body = {Keep, Again};
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Addr = 0x1004;
  Outer.Cond = local(0);
  Outer.Body = {Reload, Inner};
  HighFunc F;
  F.Body = {Outer, result(0x1020, HighExpr::makeConst(0, 8))};
  structureIfElse(F, 10);
  size_t Entries = 0;
  walkStmts(F.Body, [&](const HighStmt &S) { Entries += S.Addr == 0x1008; });
  EXPECT_EQ(Entries, 1u);
}

TEST(HighControlFlowSemantics, JoinDefaultStaysWhereAnEarlierJumpEntersIt) {
  // if (c & 1) goto pad; if (c & 2) { v = c + 5; goto join; } pad: ; v = 7;
  // join: return v. The first jump lands on the empty statement before the
  // default and runs into it, so the default cannot move into an else arm.
  auto Low = assign(0x0ff8, 3, 0);
  Low.Val =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(1, 8));
  HighStmt ToPad;
  ToPad.Kind = StmtKind::If;
  ToPad.Addr = 0x1000;
  ToPad.Cond = local(3);
  ToPad.Body = {jump(0, 0x1010)};
  auto High = assign(0x1002, 4, 0);
  High.Val =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(2, 8));
  auto Early = assign(0x1004, 2, 0);
  Early.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(0), HighExpr::makeConst(5, 8));
  Early.IsPhiCopy = true;
  HighStmt ToJoin;
  ToJoin.Kind = StmtKind::If;
  ToJoin.Addr = 0x1004;
  ToJoin.Cond = local(4);
  ToJoin.Body = {Early, jump(0, 0x1018)};
  HighStmt Pad;
  Pad.Kind = StmtKind::Block;
  Pad.Addr = 0x1010;
  HighStmt Join;
  Join.Kind = StmtKind::Block;
  Join.Addr = 0x1018;
  auto Default = assign(0x1014, 2, 7);
  Default.IsPhiCopy = true;
  HighFunc F;
  F.Body = {Low, ToPad,   High, ToJoin,
            Pad, Default, Join, result(0x101c, local(2))};
  sinkJoinDefaultsLate(F);
  EXPECT_EQ(execute(F, 1), std::optional<uint64_t>(7));
  EXPECT_EQ(execute(F, 2), std::optional<uint64_t>(7));
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(7));
  EXPECT_EQ(execute(F, 6), std::optional<uint64_t>(11));
}

namespace {
HighStmt guardedBackedge(va_t Address, uint64_t Bit) {
  // if (v & Bit) { v = v - Bit; goto 0x1010; }
  auto Step = assign(Address + 4, 1, 0);
  Step.Val =
      HighExpr::makeBinop(NdOp::INT_SUB, local(1), HighExpr::makeConst(Bit, 8));
  HighStmt Test;
  Test.Kind = StmtKind::If;
  Test.Addr = Address;
  Test.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(1), HighExpr::makeConst(Bit, 8));
  Test.Body = {Step, jump(Address + 8, 0x1010)};
  return Test;
}

// v = c; goto X; X: ; if (v != 0) { <odd: v -= 1, goto X> <v & 2: v -= 2,
// goto X> return v; } return 0;
HighFunc entryJumpBeforeItsLoopLabel() {
  auto Copy = assign(0x1000, 1, 0);
  Copy.Val = local(0);
  HighStmt Anchor;
  Anchor.Kind = StmtKind::Block;
  Anchor.Addr = 0x1010;
  HighStmt Header;
  Header.Kind = StmtKind::If;
  Header.Addr = 0x1014;
  Header.Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(1),
                                    HighExpr::makeConst(0, 8));
  Header.Body = {guardedBackedge(0x1018, 1), guardedBackedge(0x1024, 2),
                 result(0x1030, local(1))};
  // A region moved away leaves removed statements behind.
  HighStmt Removed;
  Removed.Kind = StmtKind::Nop;
  HighFunc F;
  F.Body = {Copy,    jump(0x1004, 0x1010),
            Removed, Anchor,
            Header,  result(0x1040, HighExpr::makeConst(0, 8))};
  return F;
}

size_t countKind(const HighFunc &F, StmtKind Kind) {
  size_t N = 0;
  walkStmts(F.Body, [&](const HighStmt &S) { N += S.Kind == Kind; });
  return N;
}
} // namespace

TEST(HighControlFlowSemantics, CountdownRetriesDoNotConsumeAnItem) {
  auto Add = [](va_t At, int Id, unsigned Step) {
    auto S = assign(At, Id, 0);
    S.Val = HighExpr::makeBinop(NdOp::INT_ADD, local(Id),
                                HighExpr::makeConst(Step, 8));
    return S;
  };
  auto Test = [](va_t At, NdOp Op, int Id, unsigned Value) {
    HighStmt S;
    S.Kind = StmtKind::If;
    S.Addr = At;
    S.Cond = HighExpr::makeBinop(Op, local(Id), HighExpr::makeConst(Value, 8));
    return S;
  };
  auto Init = assign(0x14, 1, 0);
  Init.Val = local(0);
  Init.IsPhiCopy = true;
  auto Step = assign(0x40, 2, 0);
  Step.Val =
      HighExpr::makeBinop(NdOp::INT_SUB, local(1), HighExpr::makeConst(1, 8));
  auto Latch = assign(0x44, 1, 0);
  Latch.IsPhiCopy = true;
  Latch.Val = local(2);
  HighStmt Leave, Retry, Done, Scan, Loop;
  Leave.Kind = StmtKind::Break;
  Retry.Kind = StmtKind::Continue;
  Done.Kind = StmtKind::Return;
  auto Refilled = Test(0x28, NdOp::INT_LESS, 3, 2);
  Refilled.Body = {Retry};
  auto End = Test(0x44, NdOp::INT_EQUAL, 1, 1);
  End.Body = {Leave};
  Scan.Kind = Loop.Kind = StmtKind::While;
  Scan.Cond = Loop.Cond = HighExpr::makeConst(1, 1);
  auto Guard = Test(0x10, NdOp::INT_NOTEQUAL, 0, 0);
  auto Run = [](HighFunc Copy, unsigned N) {
    // Observe the counters just before every void exit.
    walkStmts(Copy.Body, [&](HighStmt &S) {
      if (S.Kind == StmtKind::Return)
        S.RetVal = HighExpr::makeBinop(NdOp::INT_ADD, local(3), local(4));
    });
    return execute(Copy, N);
  };
  for (unsigned EmptyUntil : {1, 2, 3}) {
    auto Miss = Test(0x24, NdOp::INT_LESS, 3, EmptyUntil);
    Miss.Body = {Refilled, Done};
    Scan.Body = {Add(0x20, 3, 1), Miss, Leave};
    Loop.Body = {Scan, Add(0x30, 4, 16), Step, End, Latch};
    Guard.Body = {Init, Loop};
    HighFunc F;
    F.ReturnsNoValue = true;
    F.Body = {assign(4, 3, 0), assign(8, 4, 0), Guard, Done};
    const auto Original = F;
    ASSERT_TRUE(recoverHighSourceRegions(F));
    ASSERT_EQ(F.Body.size(), 5u);
    EXPECT_EQ(F.Body[3].Kind, StmtKind::While);
    EXPECT_EQ(countKind(F, StmtKind::While), 1u);
    EXPECT_EQ(countKind(F, StmtKind::Return), 1u);
    EXPECT_EQ(countKind(F, StmtKind::Break), 1u);
    EXPECT_EQ(countKind(F, StmtKind::Continue), 0u);
    for (unsigned N : {0, 1, 2, 7}) {
      EXPECT_EQ(Run(Original, N), Run(F, N));
      EXPECT_EQ(Run(F, N), !N                ? 0u
                           : EmptyUntil == 3 ? 2u
                                             : N * 17 + EmptyUntil - 1);
    }
    EXPECT_FALSE(recoverHighSourceRegions(F));
    auto Reject = [&](auto Edit) {
      auto Other = Original;
      Edit(Other.Body[2].Body.back().Body);
      recoverHighSourceRegions(Other);
      EXPECT_EQ(countKind(Other, StmtKind::While), 2u);
    };
    Reject([](auto &B) { B[0].Body.front().Dst = local(1); });
    Reject([](auto &B) { B[1].Dst = local(1); });
    Reject([](auto &B) { B[0].Body[1].Body.back().RetVal = local(3); });
    Reject([&](auto &B) {
      B[3] = Test(0x44, NdOp::INT_EQUAL, 1, 2);
      B[3].Body = {Leave};
    });
  }
}

TEST(HighControlFlowSemantics, ACheckedSentinelInitializesTheResult) {
  auto Step = assign(0x24, 2, 13);
  auto Value = assign(0x28, 3, 0);
  Value.IsPhiCopy = true;
  Value.Val = HighExpr::makeBinop(NdOp::INT_ADD, local(2), local(0));
  auto Default = assign(0x30, 3, UINT64_MAX);
  Default.IsPhiCopy = true;
  HighStmt Choice, Publish, Check;
  Choice.Kind = StmtKind::IfElse;
  Choice.Addr = 0x20;
  Choice.Cond = local(0);
  Choice.Body = {Step, Value};
  Choice.ElseBody = {Default};
  Publish.Kind = StmtKind::Store;
  Publish.StoreAddr = HighExpr::makeConst(0x8000, 8);
  Publish.StoreVal = local(3);
  Check.Kind = StmtKind::If;
  Check.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(3), Default.Val);
  Check.Body = {result(0x40, HighExpr::makeConst(7, 8))};
  HighFunc F;
  F.Body = {
      Choice, Publish, Check,
      result(0x44, HighExpr::makeLoad(Publish.StoreAddr, local(3)->Type))};
  auto Original = F;
  ASSERT_TRUE(recoverHighSourceRegions(F));
  ASSERT_EQ(F.Body.size(), 5u);
  EXPECT_EQ(F.Body.front().Addr, 0x30u);
  EXPECT_EQ(F.Body[1].Kind, StmtKind::If);
  EXPECT_EQ(countKind(F, StmtKind::IfElse), 0u);
  EXPECT_EQ(countKind(F, StmtKind::Store), 1u);
  for (uint64_t X : {UINT64_C(0), UINT64_C(2), UINT64_MAX - 13}) {
    EXPECT_EQ(execute(F, X), execute(Original, X));
    EXPECT_EQ(execute(F, X), X && X + 13 != UINT64_MAX ? X + 13 : 7u);
  }
  EXPECT_FALSE(recoverHighSourceRegions(F));

  auto Reject = [&](auto Change) {
    auto G = Original;
    Change(G.Body);
    recoverHighSourceRegions(G);
    EXPECT_EQ(countKind(G, StmtKind::IfElse), 1u);
  };
  Reject([](auto &B) { B[0].Cond = local(3); });
  Reject([](auto &B) { B[0].Body.front().Val = local(3); });
  Reject([](auto &B) { B[0].Body.back().Val = local(3); });
  Reject([](auto &B) { B[0].Body.back().Dst = local(1); });
  Reject([](auto &B) { B[0].ElseBody.front().IsPhiCopy = false; });
  // A different SSA value can still carry the same displayed local.
  Reject([](auto &B) {
    auto Named = [](int Id) {
      auto E = local(Id);
      E->Var.RenameTag = 7;
      return E;
    };
    B[0].Cond = Named(9);
    B[0].Body.back().Dst = Named(3);
    B[0].ElseBody.front().Dst = Named(3);
    B[1].StoreVal = Named(3);
    B[2].Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, Named(3),
                                    HighExpr::makeConst(UINT64_MAX, 8));
  });
  Reject([](auto &B) {
    B[2].Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(3),
                                    HighExpr::makeConst(0, 8));
  });

  // Leave a captured predicate call adjacent to its sole test. An input
  // reading the old result forbids moving the initialization past it.
  for (bool ReadsOld : {false, true}) {
    auto G = Original;
    auto Capture = assign(0x18, 4, 0);
    Capture.Val =
        HighExpr::makeCall("ready", 0x2000, {local(ReadsOld ? 3 : 0)});
    G.Body.front().Cond = HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(4),
                                              HighExpr::makeConst(0, 8));
    G.Body.insert(G.Body.begin(), Capture);
    recoverHighSourceRegions(G);
    EXPECT_EQ(G.Body.front().Addr, ReadsOld ? 0x18u : 0x30u);
    if (!ReadsOld) {
      ASSERT_EQ(G.Body.size(), 6u);
      EXPECT_EQ(G.Body[1].Addr, 0x18u);
      EXPECT_EQ(G.Body[2].Kind, StmtKind::If);
    }
  }
}

TEST(HighControlFlowSemantics, PositiveBoundAndUnitLatchMakeOneSignedTest) {
  // if (n > 0) { i = 0; do { next = i + 1; sum += next; i = next; }
  //              while (next != n); }
  auto View = [](int Id) {
    return HighExpr::makeBinop(NdOp::SUBBYTES, local(Id),
                               HighExpr::makeConst(0, 8));
  };
  auto Init = assign(0x18, 1, 0);
  Init.IsPhiCopy = true;
  auto Step = assign(0x24, 2, 0);
  Step.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
  auto Copy = assign(0x24, 3, 0);
  Copy.Val = View(2);
  auto Work = assign(0x28, 4, 0);
  Work.Val = HighExpr::makeBinop(NdOp::INT_ADD, local(4), local(3));
  auto Latch = assign(0x30, 1, 0);
  Latch.Val = View(3);
  HighStmt Anchor;
  Anchor.Kind = StmtKind::Block;
  Anchor.Addr = 0x20;
  HighStmt Loop;
  Loop.Kind = StmtKind::DoWhile;
  Loop.LoopHeaderAddr = Anchor.Addr;
  Loop.Cond = HighExpr::makeUnary(
      NdOp::BOOL_NOT, HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), View(3)));
  Loop.Body = {Anchor, Step, Copy, Work, Latch};
  HighStmt Guard;
  Guard.Kind = StmtKind::If;
  Guard.Addr = 0x14;
  Guard.Cond = HighExpr::makeUnary(
      NdOp::BOOL_NOT, HighExpr::makeBinop(NdOp::INT_SLESSEQUAL, local(0),
                                          HighExpr::makeConst(0, 8)));
  Guard.Body = {Init, Loop};
  HighFunc F;
  F.Body = {assign(0x10, 4, 0), Guard, result(0x34, local(4))};
  const auto Before = F;
  unsigned Moves = 0;
  ASSERT_TRUE(recoverHighSourceRegions(
      F, [&](const HighStmt &From, const HighStmt &To) {
        EXPECT_EQ(From.sourceAddress(), Guard.Addr);
        EXPECT_EQ(To.sourceAddress(), Guard.Addr);
        EXPECT_EQ(To.Kind, StmtKind::While);
        EXPECT_EQ(To.LoopHeaderAddr, Anchor.Addr);
        EXPECT_EQ(To.Cond->Op, NdOp::INT_SLESS);
        ++Moves;
      }));
  EXPECT_EQ(Moves, 1u);
  EXPECT_EQ(countKind(F, StmtKind::If), 0u);
  EXPECT_EQ(countKind(F, StmtKind::While), 1u);
  EXPECT_EQ(countKind(F, StmtKind::DoWhile), 0u);
  for (int64_t Input = -4; Input < 32; ++Input) {
    const uint64_t Expected = Input > 0 ? Input * (Input + 1) / 2 : 0;
    EXPECT_EQ(execute(Before, Input), Expected);
    EXPECT_EQ(execute(F, Input), Expected);
  }
  EXPECT_FALSE(recoverHighSourceRegions(F));

  // A live zero-trip result, a non-unit step, a changing bound or a
  // truncated comparison each invalidates the proof.
  F = Before;
  F.Body.back().RetVal = local(1);
  EXPECT_FALSE(recoverHighSourceRegions(F));
  F = Before;
  F.Body[1].Body[1].Body[1].Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(2, 8));
  EXPECT_FALSE(recoverHighSourceRegions(F));
  F = Before;
  F.Body[1].Body[1].Body[3] = assign(0x28, 0, 4);
  EXPECT_FALSE(recoverHighSourceRegions(F));
  F = Before;
  auto &Intrinsic = F.Body[1].Body[1].Body[3];
  Intrinsic.Kind = StmtKind::Call;
  Intrinsic.CallExpr = HighExpr::makeCall("pair", 0x2000, {});
  Intrinsic.CallExpr->IntrinsicOutputs.push_back(local(0)->Var);
  EXPECT_FALSE(recoverHighSourceRegions(F));
  F = Before;
  auto Low = View(3);
  Low->Type = NdType::makeInt(4);
  F.Body[1].Body[1].Cond =
      HighExpr::makeBinop(NdOp::INT_NOTEQUAL, local(0), Low);
  EXPECT_FALSE(recoverHighSourceRegions(F));

  // The same test may first be recovered from a trailing break, with
  // its own source address but no independent entry to the loop.
  F = Before;
  auto &Endless = F.Body[1].Body[1];
  HighStmt Stop;
  Stop.Kind = StmtKind::If;
  Stop.Addr = 0x32;
  Stop.Cond = Endless.Cond->Operands.front();
  Stop.Body.emplace_back().Kind = StmtKind::Break;
  Endless.Kind = StmtKind::While;
  Endless.Cond.reset();
  Endless.Body.push_back(Stop);
  ASSERT_TRUE(recoverHighSourceRegions(F));
  EXPECT_EQ(countKind(F, StmtKind::If), 0u);
  EXPECT_EQ(countKind(F, StmtKind::While), 1u);
  EXPECT_EQ(execute(F, 0), 0u);
  EXPECT_EQ(execute(F, 4), 10u);
}

TEST(HighControlFlowSemantics, JumpOntoTheNextStatementLeavesTheLoopVisible) {
  // Earlier rewrites can leave the entry jump right before its label. It
  // is a fall-through, so the only real entries of the label are the two
  // backedges and the region becomes one loop.
  HighFunc F = entryJumpBeforeItsLoopLabel();
  const uint64_t Inputs[] = {0, 3, 5, 6, 8};
  const uint64_t Results[] = {0, 0, 4, 4, 8};
  for (size_t I = 0; I < 5; ++I)
    ASSERT_EQ(execute(F, Inputs[I]), Results[I]);
  EXPECT_TRUE(dropJumpsToTheNextStatement(F.Body));
  EXPECT_TRUE(loopifyBackwardGotos(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  EXPECT_EQ(countKind(F, StmtKind::While), 1u);
  for (size_t I = 0; I < 5; ++I)
    EXPECT_EQ(execute(F, Inputs[I]), Results[I]) << Inputs[I];
}

TEST(HighControlFlowSemantics, JumpOntoARepeatedAddressIsNotAFallthrough) {
  // C labels the first statement printed at an address. When the address
  // also starts an earlier statement, the jump goes there, not to the
  // statement after it.
  HighFunc F = entryJumpBeforeItsLoopLabel();
  HighStmt Earlier;
  Earlier.Kind = StmtKind::Block;
  Earlier.Addr = 0x1010;
  F.Body.insert(F.Body.begin(), Earlier);
  EXPECT_FALSE(dropJumpsToTheNextStatement(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::Goto), 3u);

  // A jump that is itself entered keeps its address as an empty anchor.
  F = entryJumpBeforeItsLoopLabel();
  F.Body[1].Addr = 0x1008;
  F.Body.push_back(jump(0x1044, 0x1008));
  EXPECT_TRUE(dropJumpsToTheNextStatement(F.Body));
  ASSERT_EQ(F.Body[1].Kind, StmtKind::Block);
  EXPECT_EQ(F.Body[1].Addr, 0x1008u);
  EXPECT_TRUE(F.Body[1].Body.empty());
}

TEST(HighControlFlowSemantics, FallthroughUsesTheLabelOnTheTry) {
  // A selector at the try entry puts the original first instruction in
  // the else arm. A jump to their shared label still runs the selector.
  constexpr va_t Entry = 0x1070;
  HighStmt Guard;
  Guard.Kind = StmtKind::IfElse;
  Guard.Addr = Entry;
  Guard.Cond = local(1);
  Guard.Body = {assign(Entry, 1, 0)};
  Guard.ElseBody = {assign(Entry, 2, 7)};
  HighStmt Try;
  Try.Kind = StmtKind::SEHTry;
  Try.Addr = Entry;
  Try.EHRange = {Entry, 0x1090};
  Try.Body = {Guard, assign(0x1080, 3, 8)};
  HighEHClause Except;
  Except.Kind = HighEHClauseKind::SEHExcept;
  Except.HandlerVA = 0x1100;
  Try.EHClauses = {Except};
  Try.EHClauseBodies = {{assign(0x1100, 2, 9)}};
  HighStmt Arm = conditional(0x1050, Entry);
  Arm.Body = {assign(0x1054, 1, 1), jump(0x1058, Entry)};

  // If the address labels an earlier instruction, the jump goes there.
  HighFunc F;
  F.Body = {assign(Entry, 1, 0), Arm, Try, result(0x1090, local(2))};
  reduceSingleUseGotos(F.Body, /*SpliceRegions=*/false);
  EXPECT_EQ(countKind(F, StmtKind::Goto), 1u);
  ASSERT_EQ(F.Body.size(), 4u);
  ASSERT_FALSE(F.Body[1].Body.empty());
  EXPECT_EQ(F.Body[1].Body.back().GotoTarget, Entry);

  F.Body = {Arm, Try, result(0x1090, local(2))};
  reduceSingleUseGotos(F.Body, /*SpliceRegions=*/false);
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  ASSERT_EQ(F.Body.size(), 3u);
  ASSERT_EQ(F.Body[0].Body.size(), 1u);
  EXPECT_EQ(F.Body[0].Body.front().Kind, StmtKind::Assign);
  EXPECT_EQ(F.Body[1].Kind, StmtKind::SEHTry);
}

TEST(HighControlFlowSemantics, HandlerReceivesNoBlockFromOutside) {
  // __try { if (x) goto M; v = 1; } __except (1) { goto L; }  return v;
  // L: if (x) { M: v = 3; }  v = v + 4;  return v;
  // L is entered once, from the handler, but its block carries M, which the
  // protected body enters: moved into the handler, that jump would enter the
  // __except block, which C forbids.
  HighStmt Try;
  Try.Kind = StmtKind::SEHTry;
  Try.Addr = 0x1000;
  Try.EHRange = {0x1000, 0x1008};
  Try.Body = {conditional(0x1000, 0x1028), assign(0x1004, 1, 1)};
  HighEHClause Clause;
  Clause.Kind = HighEHClauseKind::SEHExcept;
  Clause.HandlerVA = 0x1010;
  Try.EHClauses = {Clause};
  Try.EHClauseBodies = {{jump(0x1010, 0x1020)}};
  HighStmt Nested;
  Nested.Kind = StmtKind::If;
  Nested.Addr = 0x1020;
  Nested.Cond = local(0);
  Nested.Body = {assign(0x1028, 1, 3)};
  auto Plus4 = assign(0x1030, 1, 0);
  Plus4.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(4, 8));
  HighFunc F;
  F.Body = {Try, result(0x1014, local(1)), Nested, Plus4,
            result(0x1034, local(1))};
  reduceSingleUseGotos(F.Body, /*SpliceRegions=*/true);
  std::set<va_t> InHandler;
  std::size_t JumpsIn = 0;
  for (const auto &Handler : F.Body.front().EHClauseBodies)
    walkStmts(Handler, [&](const HighStmt &S) { InHandler.insert(S.Addr); });
  walkStmts(F.Body.front().Body, [&](const HighStmt &S) {
    JumpsIn += S.Kind == StmtKind::Goto && InHandler.count(S.GotoTarget);
  });
  EXPECT_EQ(JumpsIn, 0u);
}

TEST(HighControlFlowSemantics, ElseJumpPastAStatementWithoutAddressStays) {
  // if (x & 1) { v = 1; }
  // else {
  //   if (x & 2) { v = 2; }
  //   else { if (x & 4) { v = 4; } else { v = 3; goto J; } }
  //   v = v + 10;
  // }
  // J: return v;
  // The innermost jump skips `v = v + 10`, which has no address; J follows
  // the outer if, not the middle one the jump's if/else ends.
  auto Bit = [](uint64_t Mask) {
    return HighExpr::makeBinop(NdOp::INT_AND, local(0),
                               HighExpr::makeConst(Mask, 8));
  };
  auto Copy = assign(0x1028, 1, 3);
  Copy.IsPhiCopy = true;
  HighStmt Inner;
  Inner.Kind = StmtKind::IfElse;
  Inner.Addr = 0x1020;
  Inner.Cond = Bit(4);
  Inner.Body = {assign(0x1024, 1, 4)};
  Inner.ElseBody = {Copy, jump(0, 0x1040)};
  HighStmt Middle;
  Middle.Kind = StmtKind::IfElse;
  Middle.Addr = 0x1010;
  Middle.Cond = Bit(2);
  Middle.Body = {assign(0x1014, 1, 2)};
  Middle.ElseBody = {Inner};
  auto Plus10 = assign(0, 1, 0);
  Plus10.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(10, 8));
  HighStmt Outer;
  Outer.Kind = StmtKind::IfElse;
  Outer.Addr = 0x1000;
  Outer.Cond = Bit(1);
  Outer.Body = {assign(0x1004, 1, 1)};
  Outer.ElseBody = {Middle, Plus10};
  HighStmt Label;
  Label.Kind = StmtKind::Block;
  Label.Addr = 0x1040;
  HighFunc F;
  F.Entry = 0x1000;
  F.Body = {Outer, Label, result(0x1044, local(1))};
  auto Expected = [](uint64_t X) -> uint64_t {
    return X & 1 ? 1 : X & 2 ? 12 : X & 4 ? 14 : 3;
  };
  for (uint64_t X : {0, 1, 2, 4})
    ASSERT_EQ(execute(F, X), Expected(X));
  invertSkipGotos(F);
  for (uint64_t X : {0, 1, 2, 4})
    EXPECT_EQ(execute(F, X), Expected(X)) << X;
}

TEST(HighControlFlowSemantics, TailThatCannotFaultEntersExceptProtection) {
  // __try { if (x & 1) { v = 1; goto out; } } __except (1) { v = 0;
  // return v; }  v = 2;  out: return v;
  // Returning v cannot fault, so a copy inside the __try runs the same; a
  // __finally would run around the copy instead of after the jump, and a
  // load could fault into the handler, so neither gets the copy.
  enum class Variant { ExceptOnly, Finally, Load };
  auto Build = [](Variant Kind) {
    HighStmt Leave;
    Leave.Kind = StmtKind::If;
    Leave.Addr = 0x1000;
    Leave.Cond =
        HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(1, 8));
    Leave.Body = {assign(0x1004, 1, 1), jump(0x1008, 0x1020)};
    HighStmt Try;
    Try.Kind = StmtKind::SEHTry;
    Try.Addr = 0x1000;
    Try.EHRange = {0x1000, 0x100c};
    Try.Body = {Leave};
    HighEHClause Clause;
    Clause.Kind = Kind == Variant::Finally ? HighEHClauseKind::SEHFinally
                                           : HighEHClauseKind::SEHExcept;
    Clause.HandlerVA = 0x1010;
    Try.EHClauses = {Clause};
    Try.EHClauseBodies = {{assign(0x1010, 1, 0), result(0x1014, local(1))}};
    HighStmt Tail = result(0x1020, local(1));
    if (Kind == Variant::Load)
      Tail.RetVal =
          HighExpr::makeLoad(HighExpr::makeConst(0x100, 8), NdType::makeInt(8));
    HighFunc F;
    F.Body = {Try, assign(0x1018, 1, 2), Tail};
    return F;
  };
  for (Variant Kind : {Variant::ExceptOnly, Variant::Finally, Variant::Load}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    HighFunc F = Build(Kind);
    duplicateSmallReturnTails(F.Body);
    const std::vector<HighStmt> &Protected = F.Body.front().Body;
    size_t Jumps = 0;
    walkStmts(Protected,
              [&](const HighStmt &S) { Jumps += S.Kind == StmtKind::Goto; });
    EXPECT_EQ(Jumps, Kind == Variant::ExceptOnly ? 0u : 1u);
    if (Kind == Variant::ExceptOnly)
      for (uint64_t X : {0, 1})
        EXPECT_EQ(execute(F, X), X & 1 ? 1u : 2u) << X;
  }
}

TEST(HighControlFlowSemantics, TailRunningOutOfAnExceptTryIsCopiedInside) {
  // __try { if (x & 1) { v = 1; goto out; } v = 2; out: w = 5; }
  // __except (1) { v = 9; }  return v;
  // The tail at out runs off the protected body into `return v`, which
  // cannot fault, so a copy of both runs the same inside the __try.  A
  // load after the try could fault into the handler there, and a __finally
  // would run around the copy, so neither gets one.
  enum class Variant { ExceptOnly, Finally, Load };
  auto Build = [](Variant Kind) {
    HighStmt Leave;
    Leave.Kind = StmtKind::If;
    Leave.Addr = 0x1000;
    Leave.Cond =
        HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(1, 8));
    Leave.Body = {assign(0x1004, 1, 1), jump(0x1008, 0x1010)};
    HighStmt Try;
    Try.Kind = StmtKind::SEHTry;
    Try.Addr = 0x1000;
    Try.EHRange = {0x1000, 0x1014};
    Try.Body = {Leave, assign(0x100c, 1, 2), assign(0x1010, 2, 5)};
    HighEHClause Clause;
    Clause.Kind = Kind == Variant::Finally ? HighEHClauseKind::SEHFinally
                                           : HighEHClauseKind::SEHExcept;
    Clause.HandlerVA = 0x1018;
    Try.EHClauses = {Clause};
    Try.EHClauseBodies = {{assign(0x1018, 1, 9)}};
    HighStmt Tail = result(0x1020, local(1));
    if (Kind == Variant::Load)
      Tail.RetVal =
          HighExpr::makeLoad(HighExpr::makeConst(0x100, 8), NdType::makeInt(8));
    HighFunc F;
    F.Body = {Try, Tail};
    return F;
  };
  for (Variant Kind : {Variant::ExceptOnly, Variant::Finally, Variant::Load}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    HighFunc F = Build(Kind);
    duplicateSmallReturnTails(F.Body);
    size_t Jumps = 0;
    walkStmts(F.Body.front().Body,
              [&](const HighStmt &S) { Jumps += S.Kind == StmtKind::Goto; });
    EXPECT_EQ(Jumps, Kind == Variant::ExceptOnly ? 0u : 1u);
    if (Kind == Variant::ExceptOnly)
      for (uint64_t X : {0, 1})
        EXPECT_EQ(execute(F, X), X & 1 ? 1u : 2u) << X;
  }
}

TEST(HighControlFlowSemantics, AJumpSkipsTheChecksButNotTheProtectedWork) {
  constexpr va_t Target = 0x1030, End = 0x1050;
  auto Bit = [](unsigned N) {
    return HighExpr::makeBinop(NdOp::INT_AND, local(0),
                               HighExpr::makeConst(N, 8));
  };
  auto Build = [&](bool Nested, bool EnterElse) {
    HighStmt Try;
    Try.Kind = StmtKind::SEHTry;
    Try.EHIsReducible = true;
    Try.EHClauses.emplace_back().Kind = HighEHClauseKind::SEHExcept;
    Try.EHClauseBodies.emplace_back();
    auto First = conditional(0x1000, Target);
    First.Cond = Bit(1);
    HighStmt Choose;
    Choose.Kind = StmtKind::IfElse;
    Choose.Addr = 0x1020;
    Choose.Cond = Bit(4);
    HighStmt Label;
    Label.Kind = StmtKind::Block;
    Label.Addr = Target;
    Choose.Body = {Label, assign(0x1034, 1, 40)};
    Choose.ElseBody = {assign(0x1024, 1, 20)};
    Choose.ElseBody.front().IsPhiCopy = true;
    if (EnterElse)
      std::swap(Choose.Body, Choose.ElseBody);
    if (Nested) {
      HighStmt Check;
      Check.Kind = StmtKind::IfElse;
      Check.Addr = 0x1010;
      Check.Cond = Bit(2);
      Check.Body = {assign(0x1014, 3, 2), Choose};
      Check.ElseBody = {assign(0x1018, 1, 10)};
      Check.ElseBody.front().IsPhiCopy = true;
      Choose = std::move(Check);
    }
    auto Copy = assign(0, 2, 0);
    Copy.Val = local(1);
    Copy.IsPhiCopy = true;
    Try.Body = {First, assign(0x1008, 3, 1), Choose, Copy};
    HighFunc F;
    F.Body = {
        assign(0xffc, 3, 0), Try,
        result(End, HighExpr::makeBinop(NdOp::INT_ADD, local(2), local(3)))};
    return F;
  };
  for (bool Nested : {false, true})
    for (bool EnterElse : {false, true}) {
      SCOPED_TRACE(Nested);
      SCOPED_TRACE(EnterElse);
      auto F = Build(Nested, EnterElse);
      ASSERT_TRUE(mergeJumpsIntoNextIfArms(F));
      size_t Leaves = 0;
      walkStmts(F.Body, [&](const HighStmt &S) {
        if (S.Kind != StmtKind::Goto)
          return;
        EXPECT_TRUE(S.LeavesTry);
        EXPECT_EQ(S.GotoTarget, End);
        ++Leaves;
      });
      EXPECT_EQ(Leaves, Nested ? 2u : 1u);
      for (uint64_t X = 0; X < 8; ++X) {
        // The bypass runs neither prefix. Each failure keeps just
        // the work up to its own test, and the common final copy.
        const auto Last = ((X & 4) != 0) != EnterElse ? 40u : 20u;
        const auto Want = (X & 1)              ? 40u
                          : Nested && !(X & 2) ? 11u
                                               : Last + (Nested ? 2u : 1u);
        EXPECT_EQ(execute(F, X, /*RequireExactTargets=*/true), Want) << X;
      }
    }
  // At this point the handler no longer jumps to End. Its first
  // effect still has to be entered by the two newly exposed exits.
  auto Grouped = Build(true, false);
  HighStmt Group;
  Group.Kind = StmtKind::Block;
  Group.Addr = End;
  Group.Body = {assign(0, 4, 5), assign(0, 5, 7)};
  Grouped.Body.insert(Grouped.Body.begin() + 2, Group);
  Grouped.Body.back().Addr = End + 8;
  Grouped.Body.back().RetVal =
      HighExpr::makeBinop(NdOp::INT_ADD, local(2), local(5));
  ASSERT_TRUE(flattenBlocks(Grouped.Body));
  ASSERT_EQ(Grouped.Body[2].Addr, End);
  EXPECT_FALSE(flattenBlocks(Grouped.Body));
  ASSERT_TRUE(mergeJumpsIntoNextIfArms(Grouped));
  for (uint64_t X = 0; X < 8; ++X) {
    const auto Want = (X & 1) ? 40u : !(X & 2) ? 10u : (X & 4) ? 40u : 20u;
    EXPECT_EQ(execute(Grouped, X, /*RequireExactTargets=*/true), Want + 7) << X;
  }

  // A direct join needs no artificial assignment. The copied arm
  // may be on either side of the outer condition.
  auto Plain = Build(true, true);
  auto &Protected = Plain.Body[1].Body;
  std::swap(Protected[2].Body, Protected[2].ElseBody);
  Protected.pop_back();
  Plain.Body.back().RetVal = local(1);
  ASSERT_TRUE(mergeJumpsIntoNextIfArms(Plain));
  for (uint64_t X = 0; X < 8; ++X) {
    const auto Want = (X & 1) ? 40u : (X & 2) ? 10u : (X & 4) ? 20u : 40u;
    EXPECT_EQ(execute(Plain, X, /*RequireExactTargets=*/true), Want) << X;
  }
  auto Handler = Build(true, true);
  Handler.Body[1].EHClauses.front().HandlerVA = Target;
  EXPECT_FALSE(mergeJumpsIntoNextIfArms(Handler));
  auto Duplicate = Build(false, false);
  Duplicate.Body.front().Addr = Target;
  EXPECT_FALSE(mergeJumpsIntoNextIfArms(Duplicate));
  auto Located = Build(false, false);
  Located.Body[1].Body.back().Addr = 0x1040;
  EXPECT_FALSE(mergeJumpsIntoNextIfArms(Located));
  auto Missing = Build(false, false);
  Missing.Body.back().Addr = 0;
  EXPECT_FALSE(mergeJumpsIntoNextIfArms(Missing));
  auto Ambiguous = Build(true, false);
  Ambiguous.Body.front().Addr = End;
  EXPECT_FALSE(mergeJumpsIntoNextIfArms(Ambiguous));
  auto Shared = Build(true, false);
  Shared.Body.insert(Shared.Body.begin(), conditional(0xff8, Target));
  EXPECT_FALSE(mergeJumpsIntoNextIfArms(Shared));
  auto Late = Build(false, false);
  Late.Body[1].Body.back().Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), local(3));
  EXPECT_FALSE(mergeJumpsIntoNextIfArms(Late));
  auto Finally = Build(false, true);
  Finally.Body[1].EHClauses.front().Kind = HighEHClauseKind::SEHFinally;
  EXPECT_FALSE(mergeJumpsIntoNextIfArms(Finally));
  auto Extra = Build(true, true);
  Extra.Body[1].Body[2].Body.push_back(assign(0x1038, 3, 7));
  EXPECT_FALSE(mergeJumpsIntoNextIfArms(Extra));
}

TEST(HighControlFlowSemantics, JumpIntoTheNextIfArmMergesTheTests) {
  // if (x & 1) goto L; if (x & 2) { L: v = 1; } else { v = 2; } return v;
  // is `if ((x & 1) || (x & 2))`; with L opening the else arm it is
  // `if (!(x & 1) && (x & 2))`.  The second test still runs only when the
  // first fails.  A jump to the second if would skip the first test, so a
  // label there keeps the code as it is.
  enum class Variant { Then, Else, Labeled };
  auto Bit = [](uint64_t B) {
    return HighExpr::makeBinop(NdOp::INT_AND, local(0),
                               HighExpr::makeConst(B, 8));
  };
  auto Build = [&](Variant Kind) {
    const va_t Target = Kind == Variant::Else ? 0x1018 : 0x1010;
    HighStmt Test;
    Test.Kind = StmtKind::If;
    Test.Addr = 0x1000;
    Test.Cond = Bit(1);
    Test.Body = {jump(0x1004, Target)};
    HighStmt Next;
    Next.Kind = StmtKind::IfElse;
    Next.Addr = 0x1008;
    Next.Cond = Bit(2);
    Next.Body = {assign(0x1010, 1, 1)};
    Next.ElseBody = {assign(0x1018, 1, 2)};
    HighStmt Skip;
    Skip.Kind = StmtKind::If;
    Skip.Addr = 0x1020;
    Skip.Cond = Bit(4);
    Skip.Body = {jump(0x1024, 0x1008)};
    HighFunc F;
    F.Body = {Test, Next, result(0x1030, local(1))};
    if (Kind == Variant::Labeled)
      F.Body.insert(F.Body.begin(), Skip);
    return F;
  };
  for (Variant Kind : {Variant::Then, Variant::Else, Variant::Labeled}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    HighFunc F = Build(Kind);
    EXPECT_EQ(mergeJumpsIntoNextIfArms(F), Kind != Variant::Labeled);
    size_t Jumps = 0;
    walkStmts(F.Body, [&](const HighStmt &S) {
      Jumps += S.Kind == StmtKind::Goto && S.GotoTarget != 0x1008;
    });
    EXPECT_EQ(Jumps, Kind == Variant::Labeled ? 1u : 0u);
    if (Kind == Variant::Labeled)
      continue;
    // The jump takes the arm it opens; otherwise the second test decides.
    for (uint64_t X = 0; X < 8; ++X) {
      const bool ThenArm = (X & 1) ? Kind == Variant::Then : (X & 2) != 0;
      EXPECT_EQ(execute(F, X), ThenArm ? 1u : 2u) << X;
    }
  }
}

TEST(HighControlFlowSemantics, JumpBackFromNestedArmsBecomesALoop) {
  // v = x; X: v = v + 1; if (v & 1) { if (v & 2) goto X; w = 3; } return v;
  // becomes `while (1) { v = v + 1; if (v & 1) { if (v & 2) continue; w = 3;
  // } break; }`.  A loose break in the region would bind to the new loop,
  // so it keeps the jump.
  auto Build = [](bool LooseBreak) {
    auto Bump = [](va_t Address) {
      HighStmt S;
      S.Kind = StmtKind::Assign;
      S.Addr = Address;
      S.Dst = local(1);
      S.Val = HighExpr::makeBinop(NdOp::INT_ADD, local(1),
                                  HighExpr::makeConst(1, 8));
      return S;
    };
    auto Bit = [](uint64_t B) {
      return HighExpr::makeBinop(NdOp::INT_AND, local(1),
                                 HighExpr::makeConst(B, 8));
    };
    HighStmt Init;
    Init.Kind = StmtKind::Assign;
    Init.Addr = 0x0ff0;
    Init.Dst = local(1);
    Init.Val = local(0);
    HighStmt Inner;
    Inner.Kind = StmtKind::If;
    Inner.Addr = 0x1008;
    Inner.Cond = Bit(2);
    Inner.Body = {jump(0x100c, 0x1000)};
    HighStmt Outer;
    Outer.Kind = StmtKind::If;
    Outer.Addr = 0x1004;
    Outer.Cond = Bit(1);
    Outer.Body = {Inner, assign(0x1010, 2, 3)};
    if (LooseBreak) {
      HighStmt Leave;
      Leave.Kind = StmtKind::Break;
      Outer.Body.push_back(Leave);
    }
    HighFunc F;
    F.Body = {Init, Bump(0x1000), Outer, result(0x1020, local(1))};
    return F;
  };
  for (bool LooseBreak : {false, true}) {
    SCOPED_TRACE(LooseBreak);
    HighFunc F = Build(LooseBreak);
    EXPECT_EQ(loopsForNestedJumpsBack(F.Body), !LooseBreak);
    size_t Jumps = 0, Loops = 0;
    walkStmts(F.Body, [&](const HighStmt &S) {
      Jumps += S.Kind == StmtKind::Goto;
      Loops += S.Kind == StmtKind::While;
    });
    EXPECT_EQ(Jumps, LooseBreak ? 1u : 0u);
    EXPECT_EQ(Loops, LooseBreak ? 0u : 1u);
    if (LooseBreak)
      continue;
    for (uint64_t X = 0; X < 8; ++X) {
      uint64_t V = X + 1;
      while ((V & 3) == 3)
        ++V;
      EXPECT_EQ(execute(F, X), V) << X;
    }
  }
}

TEST(HighControlFlowSemantics, LoopJumpsBecomeBreakAndContinue) {
  // v = x; while (1) { X: v = v + 1; if (v & 1) goto X; if (v & 4) goto Out;
  // v = v + 2; } Out: return v;
  // The jump to the top of the always-true loop is `continue` and the jump
  // to what follows it is `break`.  Inside a switch, `break` would only
  // leave the switch, so a jump out of the loop from a case stays.
  auto Build = [](bool InSwitch) {
    auto Add = [](va_t Address, uint64_t N) {
      HighStmt S;
      S.Kind = StmtKind::Assign;
      S.Addr = Address;
      S.Dst = local(1);
      S.Val = HighExpr::makeBinop(NdOp::INT_ADD, local(1),
                                  HighExpr::makeConst(N, 8));
      return S;
    };
    auto Test = [](va_t Address, uint64_t Bit, va_t Target) {
      HighStmt S;
      S.Kind = StmtKind::If;
      S.Addr = Address;
      S.Cond = HighExpr::makeBinop(NdOp::INT_AND, local(1),
                                   HighExpr::makeConst(Bit, 8));
      S.Body = {jump(Address + 4, Target)};
      return S;
    };
    HighStmt Init;
    Init.Kind = StmtKind::Assign;
    Init.Addr = 0x0ff0;
    Init.Dst = local(1);
    Init.Val = local(0);
    HighStmt Leave = Test(0x1010, 4, 0x1030);
    if (InSwitch) {
      HighStmt Dispatch;
      Dispatch.Kind = StmtKind::Switch;
      Dispatch.Addr = 0x1010;
      Dispatch.SwitchExpr = HighExpr::makeBinop(NdOp::INT_AND, local(1),
                                                HighExpr::makeConst(4, 8));
      Dispatch.Cases = {{4, {jump(0x1014, 0x1030)}}};
      Leave = Dispatch;
    }
    HighStmt Loop;
    Loop.Kind = StmtKind::While;
    Loop.Cond = HighExpr::makeConst(1, 1);
    Loop.Body = {Add(0x1000, 1), Test(0x1008, 1, 0x1000), Leave,
                 Add(0x1020, 2)};
    HighFunc F;
    F.Body = {Init, Loop, result(0x1030, local(1))};
    return F;
  };
  for (bool InSwitch : {false, true}) {
    SCOPED_TRACE(InSwitch);
    HighFunc F = Build(InSwitch);
    EXPECT_TRUE(loopJumpsAsBreakAndContinue(F.Body));
    size_t Jumps = 0;
    walkStmts(F.Body,
              [&](const HighStmt &S) { Jumps += S.Kind == StmtKind::Goto; });
    EXPECT_EQ(Jumps, InSwitch ? 1u : 0u);
    for (uint64_t X = 0; X < 8; ++X) {
      uint64_t V = X;
      while (true) {
        ++V;
        if (V & 1)
          continue;
        if (V & 4)
          break;
        V += 2;
      }
      EXPECT_EQ(execute(F, X), V) << X;
    }
  }
}

TEST(HighControlFlowSemantics, TrimmedJoinJumpKeepsTheLabelOthersEnter) {
  // v = 0; if (x & 4) goto J; if (x & 1) { v = 1; J: goto Out; } else {
  // v = 2; } Out: return v;
  // The arm's trailing jump to Out is redundant once Out follows the if,
  // but `goto J` still lands on that jump, so its label must stay.
  HighStmt Enter;
  Enter.Kind = StmtKind::If;
  Enter.Addr = 0x1000;
  Enter.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(4, 8));
  Enter.Body = {jump(0x1002, 0x1018)};
  HighStmt Split;
  Split.Kind = StmtKind::IfElse;
  Split.Addr = 0x1004;
  Split.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(1, 8));
  Split.Body = {assign(0x1008, 1, 1), jump(0x1018, 0x1030)};
  Split.ElseBody = {assign(0x1020, 1, 2)};
  HighFunc F;
  F.Body = {assign(0x0ff0, 1, 0), Enter, Split, result(0x1030, local(1))};
  structureIfElse(F, 10);
  std::set<va_t> Starts, Targets;
  walkStmts(F.Body, [&](const HighStmt &S) {
    Starts.insert(S.Addr);
    if (S.Kind == StmtKind::Goto)
      Targets.insert(S.GotoTarget);
  });
  for (va_t Target : Targets)
    EXPECT_TRUE(Starts.count(Target)) << "no statement at " << Target;
}

TEST(HighControlFlowSemantics, ReturnCopiesCanEndAtTheirRegisterPhi) {
  enum Case {
    Plain,
    Renamed,
    Intervening,
    Ordinary,
    Narrow,
    OtherRead,
    Named,
    Continuation,
    Entry,
    Computation,
    NamedInput,
    Reload,
    Call
  };
  for (auto Mode :
       {Plain, Renamed, Intervening, Ordinary, Narrow, OtherRead, Named,
        Continuation, Entry, Computation, NamedInput, Reload, Call}) {
    SCOPED_TRACE(Mode);
    auto R = local(7);
    R->Var.Kind = MedVar::Reg;
    R->Var.RegOff = getTargetRegInfo(Arch::X64).IntReturnReg;
    if (Mode == Renamed || Mode == Intervening)
      R->Var.RenameTag = 3;
    R->Type = NdType::makeInt(8);
    auto Copy = [&](va_t At, unsigned N) {
      auto S = assign(At, 7, N);
      S.Dst = R;
      S.IsPhiCopy = Mode != Ordinary;
      S.KeepsName = Mode == Named;
      if (Mode == Narrow)
        S.Val = HighExpr::makeConst(N, 4);
      if (Mode == NamedInput) {
        S.Val = local(3);
        S.Val->Type = NdType::makeInt(8);
      }
      if (Mode == Reload)
        S.Val = HighExpr::makeLoad(local(3), NdType::makeInt(8));
      if (Mode == Call)
        S.Val = HighExpr::makeCall("produce", 0x2000, {});
      return S;
    };
    auto Exit = [&](va_t At) {
      auto S = result(At, R);
      if (Mode == Continuation)
        S.CxxContinuationReturnTargets = {0x3000};
      if (Mode == Computation)
        S.RetVal =
            HighExpr::makeBinop(NdOp::INT_ADD, R, HighExpr::makeConst(1, 8));
      return S;
    };
    HighStmt Guard;
    Guard.Kind = StmtKind::If;
    Guard.Cond = Mode == OtherRead ? R : local(0);
    Guard.Body = {Copy(0x10, 23), Exit(0x14)};
    HighStmt Anchor;
    Anchor.Addr = 0x24;
    HighFunc F;
    F.Body = {Guard, Copy(0x20, 17), Anchor, Exit(0x28)};
    if (Mode == Intervening) {
      F.Body[0].Body.insert(F.Body[0].Body.begin() + 1, assign(0x12, 3, 3));
      F.Body[2] = assign(0x24, 4, 4);
    }
    std::set<va_t> Entries;
    if (Mode == Entry)
      Entries = {0x14, 0x24};
    const auto Original = F;
    const bool Fold = Mode == Plain || Mode == Renamed;
    EXPECT_EQ(foldTempsInReturnTails(F.Body, Entries), Fold);
    if (!Fold)
      continue;
    ASSERT_EQ(F.Body.size(), 3u);
    EXPECT_EQ(F.Body[1].Addr, 0x24u);
    ASSERT_EQ(F.Body.front().Body.size(), 1u);
    EXPECT_EQ(F.Body.front().Body.front().RetVal->ConstVal, 23u);
    EXPECT_EQ(F.Body.back().RetVal->ConstVal, 17u);
    for (unsigned N : {0, 1})
      EXPECT_EQ(execute(Original, N), execute(F, N));
    EXPECT_FALSE(foldTempsInReturnTails(F.Body, Entries));
  }
}

TEST(HighControlFlowSemantics, CopiedReturnTailsFoldTheirTemporaries) {
  // if (x & 1) { t = v; return t + 1; } t = v; return t + 1;
  // Both copies of the tail assign t, so neither is a single assignment,
  // yet each run ends in a return: its read takes v directly.  A temporary
  // also read outside its own run, and an update of a variable, stay.
  auto Temp = [](int Id, int Ver) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.Id = Id;
    V.SSAVer = Ver;
    V.Size = 8;
    V.TheArch = Arch::X64;
    return HighExpr::makeVar(V, NdType::makeInt(8));
  };
  auto Copy = [&](va_t Address, ExprPtr Dst, ExprPtr Val) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Addr = Address;
    S.Dst = std::move(Dst);
    S.Val = std::move(Val);
    return S;
  };
  auto Plus = [](ExprPtr A, uint64_t N) {
    return HighExpr::makeBinop(NdOp::INT_ADD, std::move(A),
                               HighExpr::makeConst(N, 8));
  };
  enum class Variant { Copies, ReadElsewhere, Update };
  auto Build = [&](Variant Kind) {
    HighStmt Arm;
    Arm.Kind = StmtKind::If;
    Arm.Addr = 0x1000;
    Arm.Cond =
        HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(1, 8));
    Arm.Body = {Copy(0x1004, Temp(7, 1), local(1)),
                result(0x1008, Plus(Temp(7, 1), 1))};
    HighFunc F;
    F.Body = {assign(0x0ff0, 1, 5), Arm};
    if (Kind == Variant::ReadElsewhere)
      F.Body.push_back(Copy(0x1010, local(2), Temp(7, 1)));
    if (Kind == Variant::Update) {
      F.Body.front() = Copy(0x0ff0, Temp(7, 1), HighExpr::makeConst(5, 8));
      F.Body[1].Body.front() = Copy(0x1004, Temp(7, 2), Plus(Temp(7, 1), 20));
      F.Body[1].Body.back() = result(0x1008, Temp(7, 2));
    }
    F.Body.push_back(
        Copy(0x1014, Temp(7, Kind == Variant::Update ? 2 : 1),
             Kind == Variant::Update ? Plus(Temp(7, 1), 20) : local(1)));
    F.Body.push_back(result(
        0x1018, Kind == Variant::Update ? Temp(7, 2) : Plus(Temp(7, 1), 1)));
    return F;
  };
  for (Variant Kind :
       {Variant::Copies, Variant::ReadElsewhere, Variant::Update}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    HighFunc F = Build(Kind);
    EXPECT_EQ(foldTempsInReturnTails(F.Body), Kind == Variant::Copies);
    if (Kind != Variant::Copies)
      continue;
    size_t Assigns = 0;
    walkStmts(F.Body, [&](const HighStmt &S) {
      Assigns += S.Kind == StmtKind::Assign && S.Dst &&
                 S.Dst->Kind == ExprKind::Var && S.Dst->Var.Id == 7;
    });
    EXPECT_EQ(Assigns, 0u);
    for (uint64_t X = 0; X < 2; ++X)
      EXPECT_EQ(execute(F, X), 6u) << X;
  }
}

TEST(HighControlFlowSemantics, JumpToWhatFollowsATryBecomesAnElseArm) {
  // __try { if (x & 1) { v = 1; goto out; } v = 2; } __except (1) { v = 9; }
  // out: return v;
  // Falling off the protected body reaches out as the jump does, so the
  // rest of the body becomes the else arm.  An __except body continues
  // after the try the same way; a __finally body does not when it runs for
  // an exception, so its jump stays.
  enum class Where { Body, Except, Finally };
  auto Build = [](Where Site) {
    HighStmt Leave;
    Leave.Kind = StmtKind::If;
    Leave.Addr = 0x1000;
    Leave.Cond =
        HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(1, 8));
    Leave.Body = {assign(0x1004, 1, 1), jump(0x1008, 0x1030)};
    std::vector<HighStmt> Jumping = {Leave, assign(0x100c, 1, 2)};
    HighStmt Try;
    Try.Kind = StmtKind::SEHTry;
    Try.Addr = 0x1000;
    Try.EHRange = {0x1000, 0x1010};
    HighEHClause Clause;
    Clause.Kind = Site == Where::Finally ? HighEHClauseKind::SEHFinally
                                         : HighEHClauseKind::SEHExcept;
    Clause.HandlerVA = 0x1020;
    Try.EHClauses = {Clause};
    if (Site == Where::Body) {
      Try.Body = Jumping;
      Try.EHClauseBodies = {{assign(0x1020, 1, 9)}};
    } else {
      Try.Body = {assign(0x0ff8, 1, 5)};
      for (HighStmt &S : Jumping)
        S.Addr += 0x20;
      Jumping.front().Body[0].Addr += 0x20;
      Jumping.front().Body[1].Addr += 0x20;
      Try.EHClauseBodies = {Jumping};
    }
    HighStmt Label;
    Label.Kind = StmtKind::Block;
    Label.Addr = 0x1030;
    HighFunc F;
    F.Entry = 0x0ff8;
    F.Body = {Try, Label, result(0x1034, local(1))};
    return F;
  };
  for (Where Site : {Where::Body, Where::Except, Where::Finally}) {
    SCOPED_TRACE(static_cast<int>(Site));
    HighFunc F = Build(Site);
    std::vector<uint64_t> Before;
    for (uint64_t X : {0, 1})
      Before.push_back(*execute(F, X));
    elseArmsForFallthroughJumps(F);
    for (uint64_t X : {0, 1})
      EXPECT_EQ(execute(F, X), Before[X]) << X;
    const HighStmt &Try = F.Body.front();
    ASSERT_EQ(Try.Kind, StmtKind::SEHTry);
    const std::vector<HighStmt> &Holder =
        Site == Where::Body ? Try.Body : Try.EHClauseBodies.front();
    size_t Jumps = 0;
    walkStmts(Holder,
              [&](const HighStmt &S) { Jumps += S.Kind == StmtKind::Goto; });
    EXPECT_EQ(Jumps, Site == Where::Finally ? 1u : 0u);
  }
}

TEST(HighControlFlowSemantics, TailCopiesStayInTheirTryProtection) {
  // __try { v = 5; goto out; } __except (1) { goto out; } return 0;
  // out: observe(); return v;
  // The handler runs in the protection around the try, so its jump may
  // become a copy of `out`.  The protected body's may not: observe() would
  // then be guarded, and a fault in it would reach the handler.
  auto Build = [] {
    HighStmt Try;
    Try.Kind = StmtKind::SEHTry;
    Try.Addr = 0x1000;
    Try.EHRange = {0x1000, 0x1008};
    Try.Body = {assign(0x1000, 1, 5), jump(0x1004, 0x1020)};
    HighEHClause Clause;
    Clause.Kind = HighEHClauseKind::SEHExcept;
    Clause.HandlerVA = 0x1010;
    Try.EHClauses = {Clause};
    Try.EHClauseBodies = {{jump(0x1010, 0x1020)}};
    HighStmt Observe;
    Observe.Kind = StmtKind::Call;
    Observe.Addr = 0x1020;
    Observe.CallExpr = HighExpr::makeCall("observe", 0x5000, {});
    HighFunc F;
    F.Body = {Try, result(0x1008, HighExpr::makeConst(0, 8)), Observe,
              result(0x1024, local(1))};
    return F;
  };
  HighFunc F = Build();
  EXPECT_TRUE(duplicateSmallReturnTails(F.Body));
  const HighStmt &Try = F.Body.front();
  ASSERT_EQ(Try.Kind, StmtKind::SEHTry);
  ASSERT_FALSE(Try.Body.empty());
  EXPECT_EQ(Try.Body.back().Kind, StmtKind::Goto);
  ASSERT_EQ(Try.EHClauseBodies.size(), 1u);
  ASSERT_FALSE(Try.EHClauseBodies[0].empty());
  EXPECT_EQ(Try.EHClauseBodies[0].back().Kind, StmtKind::Return);

  // With the handler ending in its own return, the protected body's jump
  // moves after the statement, where the copy may replace it.
  EXPECT_TRUE(hoistTryExitJumps(F.Body));
  ASSERT_EQ(F.Body.front().Body.size(), 1u);
  ASSERT_GE(F.Body.size(), 2u);
  EXPECT_EQ(F.Body[1].Kind, StmtKind::Goto);
  EXPECT_TRUE(duplicateSmallReturnTails(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);

  // Another try's handler may be the jump itself: its label stays.
  F = Build();
  ASSERT_EQ(F.Body.front().Body.back().Kind, StmtKind::Goto);
  const va_t Moved = F.Body.front().Body.back().Addr;
  F.Body.front().EHClauseBodies = {{result(0x1010, local(1))}};
  HighStmt Other = F.Body.front();
  Other.Addr = 0x1040;
  Other.Body = {assign(0x1040, 1, 3)};
  Other.EHClauses.front().HandlerVA = Moved;
  Other.EHClauseBodies = {{}};
  F.Body.push_back(std::move(Other));
  EXPECT_TRUE(hoistTryExitJumps(F.Body));
  ASSERT_FALSE(F.Body.front().Body.empty());
  EXPECT_EQ(F.Body.front().Body.back().Kind, StmtKind::Block);
  EXPECT_EQ(F.Body.front().Body.back().Addr, Moved);

  // A handler that falls through would run the moved jump too.
  F = Build();
  F.Body.front().EHClauseBodies = {{assign(0x1010, 1, 7)}};
  EXPECT_FALSE(hoistTryExitJumps(F.Body));
  EXPECT_EQ(F.Body.front().Body.back().Kind, StmtKind::Goto);
}

TEST(HighControlFlowSemantics, ASharedKernelSiteKeepsOneTableEntry) {
  // For WARN_ONCE, executing one copy per path is not equivalent to a
  // single site: each copy would acquire its own "already warned" bit.
  for (const auto Id :
       {Intrinsic::None, Intrinsic::X86LinuxWarn, Intrinsic::X86LinuxJumpLabel,
        Intrinsic::A64_LinuxAlternativeApplied, Intrinsic::A64_LinuxFaultLoad,
        Intrinsic::A64_LinuxFaultStore, Intrinsic::A64_LinuxKVMAT}) {
    SCOPED_TRACE(static_cast<unsigned>(Id));
    HighStmt Event;
    Event.Kind = StmtKind::Call;
    Event.Addr = 0x1020;
    Event.CallExpr =
        HighExpr::makeCall("observe", 0, {HighExpr::makeConst(3, 2)});
    Event.CallExpr->IntrinsicId = Id;
    auto Peer = HighExpr::makeCall("observe", 0, {HighExpr::makeConst(3, 2)});
    Peer->IntrinsicId = Id;
    EXPECT_TRUE(Event.CallExpr->structuralEq(*Event.CallExpr));
    EXPECT_EQ(Event.CallExpr->structuralEq(*Peer), Id == Intrinsic::None);
    HighFunc F;
    F.Body = {assign(0x1000, 1, 7), conditional(0x1004, 0x1020),
              assign(0x1008, 1, 5), Event, result(0x1024, local(1))};
    duplicateSmallReturnTails(F.Body);
    EXPECT_EQ(countKind(F, StmtKind::Call), Id == Intrinsic::None ? 2u : 1u);

    // A nested exit can also copy the statements it skips to each
    // remaining arm, independently of return-tail duplication.
    HighStmt Outer;
    Outer.Kind = StmtKind::If;
    Outer.Addr = 0x1000;
    Outer.Cond = local(0);
    Outer.Body = {conditional(0x1008, 0x1030), assign(0x1014, 1, 10)};
    F.Body = {assign(0x0ff0, 1, 0), conditional(0x0ff8, 0x1030), Outer, Event,
              result(0x1030, local(1))};
    reduceSingleUseGotos(F.Body, true);
    EXPECT_EQ(countKind(F, StmtKind::Call), Id == Intrinsic::None ? 2u : 1u);
  }
}

TEST(HighControlFlowSemantics, TemporariesReadOnceStayOutOfTheTailLimit) {
  // v = 7; if (c) goto tail; v = 5;
  // tail: t5 = v + 1; t6 = t5 * 3; m[0] = t6; m[1] = 1; m[2] = 2;
  //       m[3] = 3; m[4] = 4; return v;
  // Each temporary prints inside its one read, so by printed size the tail
  // counts as its five stores and the jump becomes a copy of it.  A
  // temporary read twice prints on its own and counts, which makes the tail
  // too long.
  auto Put = [](va_t Address, uint64_t Slot, ExprPtr Value) {
    HighStmt S;
    S.Kind = StmtKind::Store;
    S.Addr = Address;
    S.StoreAddr = HighExpr::makeConst(0x9000 + 8 * Slot, 8);
    S.StoreVal = std::move(Value);
    return S;
  };
  auto Compute = [](va_t Address, int Id, NdOp Op, ExprPtr From, uint64_t N) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Addr = Address;
    S.Dst = local(Id);
    S.Val = HighExpr::makeBinop(Op, std::move(From), HighExpr::makeConst(N, 8));
    return S;
  };
  for (bool ReadTwice : {false, true}) {
    SCOPED_TRACE(ReadTwice);
    ExprPtr Stored = local(6);
    if (ReadTwice)
      Stored = HighExpr::makeBinop(NdOp::INT_ADD, local(6), local(6));
    HighFunc F;
    F.Body = {assign(0x1000, 1, 7),
              conditional(0x1004, 0x1020),
              assign(0x1008, 1, 5),
              Compute(0x1020, 5, NdOp::INT_ADD, local(1), 1),
              Compute(0x1024, 6, NdOp::INT_MULT, local(5), 3),
              Put(0x1028, 0, std::move(Stored)),
              Put(0x102c, 1, HighExpr::makeConst(1, 8)),
              Put(0x1030, 2, HighExpr::makeConst(2, 8)),
              Put(0x1034, 3, HighExpr::makeConst(3, 8)),
              Put(0x1038, 4, HighExpr::makeConst(4, 8)),
              result(0x103c, local(1))};
    // By statement count the tail is too long either way.
    EXPECT_FALSE(duplicateSmallReturnTails(F.Body));
    EXPECT_EQ(duplicateSmallReturnTails(F.Body, /*PrintedSize=*/true),
              !ReadTwice);
    EXPECT_EQ(countKind(F, StmtKind::Goto), ReadTwice ? 1u : 0u);
    for (uint64_t X = 0; X < 2; ++X)
      EXPECT_EQ(execute(F, X), std::optional<uint64_t>(X ? 7 : 5)) << X;
  }
}

TEST(HighControlFlowSemantics, AValueReadManyTimesIsNamedOnce) {
  // e0 = x; e(k+1) = e(k) * 3 + (e(k) & 0xff): each level reads the one
  // below twice, so the returned expression prints 2^12 copies of x.
  // Naming the repeated levels keeps every printed expression small, and
  // the result is unchanged.
  auto Typed = [](ExprPtr E) {
    E->Type = NdType::makeInt(8);
    return E;
  };
  ExprPtr Level = local(0);
  Level->Type = NdType::makeInt(8);
  for (unsigned K = 0; K < 12; ++K)
    Level = Typed(HighExpr::makeBinop(
        NdOp::INT_ADD,
        Typed(HighExpr::makeBinop(NdOp::INT_MULT, Level,
                                  HighExpr::makeConst(3, 8))),
        Typed(HighExpr::makeBinop(NdOp::INT_AND, Level,
                                  HighExpr::makeConst(0xff, 8)))));
  HighFunc F;
  F.Body = {result(0x10, Level)};
  const std::vector<uint64_t> Inputs{0, 1, 0xff, 0x1234567, ~uint64_t{0}};
  std::vector<std::optional<uint64_t>> Expected;
  for (uint64_t Input : Inputs)
    Expected.push_back(execute(F, Input));
  EXPECT_TRUE(nameRepeatedValues(F));
  // Printed in full, each statement's expressions stay small.
  std::function<uint64_t(const ExprPtr &)> Printed = [&](const ExprPtr &E) {
    uint64_t N = 1;
    if (E)
      for (const ExprPtr &Operand : E->Operands)
        N = std::min<uint64_t>(N + Printed(Operand), 1u << 20);
    return N;
  };
  unsigned Names = 0;
  for (const HighStmt &S : F.Body) {
    EXPECT_LE(Printed(S.Kind == StmtKind::Return ? S.RetVal : S.Val), 512u);
    Names += S.Kind == StmtKind::Assign && S.KeepsName;
  }
  EXPECT_GT(Names, 0u);
  for (size_t I = 0; I != Inputs.size(); ++I)
    EXPECT_EQ(execute(F, Inputs[I]), Expected[I]) << Inputs[I];
}

TEST(HighControlFlowSemantics, ALaneOfAJoinIsThatLane) {
  // A 16-byte value joined from four 4-byte lanes, read back at bytes 8..11,
  // is the third lane; a comparison of two constants and a selection on a
  // constant fold to what they select.
  auto Int = [](uint16_t Bytes) { return NdType::makeInt(Bytes); };
  auto Lane = [&](uint64_t Factor) {
    auto Times = HighExpr::makeBinop(NdOp::INT_MULT, local(0),
                                     HighExpr::makeConst(Factor, 8));
    Times->Type = Int(8);
    auto Low =
        HighExpr::makeBinop(NdOp::SUBBYTES, Times, HighExpr::makeConst(0, 4));
    Low->Type = Int(4);
    return Low;
  };
  auto Join = [&](ExprPtr High, ExprPtr Low, uint16_t Bytes) {
    auto J = HighExpr::makeBinop(NdOp::CONCAT, std::move(High), std::move(Low));
    J->Type = Int(Bytes);
    return J;
  };
  ExprPtr Vector =
      Join(Join(Lane(7), Lane(5), 8), Join(Lane(3), Lane(2), 8), 16);
  auto Read =
      HighExpr::makeBinop(NdOp::SUBBYTES, Vector, HighExpr::makeConst(8, 4));
  Read->Type = Int(4);
  auto Less = HighExpr::makeBinop(NdOp::INT_LESS, HighExpr::makeConst(30, 4),
                                  HighExpr::makeConst(32, 4));
  Less->Type = Int(1);
  auto Select = std::make_shared<HighExpr>();
  Select->Kind = ExprKind::BinOp;
  Select->Op = NdOp::SELECT;
  Select->Type = Int(4);
  Select->Operands = {Less, Read, HighExpr::makeConst(0, 4)};
  HighFunc F;
  F.Body = {result(0x10, Select)};
  simplifyAllExprs(F.Body);
  const ExprPtr &Root = F.Body[0].RetVal;
  ASSERT_TRUE(Root);
  ASSERT_EQ(Root->Kind, ExprKind::BinOp);
  EXPECT_EQ(Root->Op, NdOp::SUBBYTES);
  ASSERT_EQ(Root->Operands.size(), 2u);
  ASSERT_EQ(Root->Operands[0]->Kind, ExprKind::BinOp);
  EXPECT_EQ(Root->Operands[0]->Op, NdOp::INT_MULT);
  EXPECT_EQ(Root->Operands[0]->Operands[1]->ConstVal, 5u);
}

TEST(HighControlFlowSemantics, ARecordFieldTakesItsOwnTypeOfASlicedLocal) {
  // `return {rax, edx}` where edx holds a signed 32-bit local, read as the
  // field's uint32_t through the register's low bytes: the whole register, or
  // its sign extension.  The slice folds into the signed local, and the C
  // initializer converts it to the field's type.
  for (const bool Extended : {false, true}) {
    SCOPED_TRACE(Extended);
    const TypeRef Record = NdType::makeStruct(
        {NdType::makeInt(8, false), NdType::makeInt(4, false)});
    ASSERT_TRUE(Record);
    Record->RegisterReturnRecord = true;
    ExprPtr Wide = local(0);
    Wide->Type = NdType::makeInt(8, false);
    MedVar Narrow;
    Narrow.Kind = MedVar::Temp;
    Narrow.Id = 1;
    Narrow.Size = 4;
    ExprPtr Value = HighExpr::makeVar(Narrow, NdType::makeInt(4, true));
    if (Extended) {
      Value = HighExpr::makeUnary(NdOp::INT_SEXT, Value);
      Value->Type = NdType::makeInt(8, true);
    }
    ExprPtr Pair = HighExpr::makeRecord(Record, {Wide, byteSlice(Value, 0, 4)});
    ASSERT_EQ(Pair->Kind, ExprKind::Record);
    HighFunc F;
    F.Name = "pair";
    F.Entry = 0x1000;
    F.ReturnType = Record;
    F.Body = {result(0x1000, Pair)};
    simplifyAllExprs(F.Body);
    const ExprPtr &Root = F.Body[0].RetVal;
    ASSERT_EQ(Root->Kind, ExprKind::Record);
    ASSERT_EQ(Root->Operands.size(), 2u);
    EXPECT_EQ(Root->Operands[1]->Kind, ExprKind::Var);
    std::string Source;
    llvm::raw_string_ostream Stream(Source);
    ASSERT_TRUE(HighCEmitter().emit({F}, Stream, {}));
    Stream.flush();
    const size_t Return = Source.find("return (struct ");
    ASSERT_NE(Return, std::string::npos) << Source;
    const std::string Initializer =
        Source.substr(Return, Source.find(";\n", Return) - Return);
    EXPECT_NE(Initializer.find(", (uint32_t)"), std::string::npos) << Source;
  }
}

TEST(HighControlFlowSemantics, COFFGuardDispatchTailRequiresACompleteJump) {
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Segment Code;
  Code.VA = 0x1000;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Data = {0xff, 0x25, 0xfa, 0x0f, 0x00, 0x00, 0xcc};
  Code.Size = Code.FileSz = Code.Data.size();
  Image.Segments.push_back(Code);
  Segment Data;
  Data.VA = 0x2000;
  Data.Flags = SegmentFlags::Readable;
  Data.Size = Data.FileSz = 16;
  Data.Data.resize(Data.Size);
  Image.Segments.push_back(Data);
  auto &Frame = Image.ExceptionMetadata.Functions.emplace_back();
  Frame.CodeRange = {0x1000, 0x1006};
  Frame.Encoding = ExceptionEncoding::X64UnwindV1;
  Image.ExceptionMetadata.rebuildIndex();
  CEmitterOptions Options;
  Options.Format = Image.Format;
  Options.TheArch = Image.Arch;
  Options.Image = &Image;
  HighFunc F;
  F.Entry = Code.VA;
  F.Name = "dispatch_word";
  F.OriginalSize = Frame.CodeRange.size();
  F.ExceptionMetadata = Frame;
  F.ReturnType = NdType::makeInt(8);
  auto Call = HighExpr::makeCall("indirect", F.Entry, {});
  Call->IsIndirectCall = Call->IsTailCall = true;
  Call->CallSiteAddr = F.Entry;
  auto Slot =
      HighExpr::makeConst(Data.VA, 8, ConstantAddressProvenance::Address);
  Call->IndirectTarget =
      HighExpr::makeLoad(Slot, F.ReturnType, NdMemoryOrdering::None,
                         NdMemoryAddressSpace::Default);
  Call->Type = F.ReturnType;
  F.Body = {assign(F.Entry, 1, 0), result(F.Entry, local(1))};
  F.Body.front().Val = Call;
  auto Check = [&](bool Expected) {
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
    EXPECT_EQ(llvm::StringRef(Source).contains("jmpq *%c0(%%rip)"), Expected)
        << Source;
    if (Expected)
      EXPECT_NE(
          Source.find("__attribute__((naked)) int64_t dispatch_word(void)"),
          std::string::npos)
          << Source;
  };
  Check(false);
  ASSERT_TRUE(Image.recordRuntimeCallablePointerSlot(
      Data.VA, RuntimeCallablePointerSlotKind::GuardCFDispatch));
  Check(true);
  Image.RuntimeCallablePointerSlots.front().Kind =
      RuntimeCallablePointerSlotKind::GuardCFCheck;
  Check(false);
  Image.RuntimeCallablePointerSlots.front().Kind =
      RuntimeCallablePointerSlotKind::GuardCFDispatch;
  auto &Bytes = Image.Segments.front().Data;
  Bytes[1] = 0x15;
  Check(false);
  Bytes[1] = 0x25;
  --Bytes[2];
  Check(false);
  ++Bytes[2];
  ++Frame.CodeRange.End;
  Check(false);
  --Frame.CodeRange.End;
  Frame.UnwindOperations.emplace_back().Kind =
      UnwindOperationKind::AllocateStack;
  Check(false);
  Frame.UnwindOperations.clear();
  Slot->ConstVal += 8;
  Check(false);
  Slot->ConstVal -= 8;
  Call->IsTailCall = false;
  Check(false);
}

TEST(HighControlFlowSemantics, COFFRegisterThunkRequiresExactTailAndFrame) {
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X64;
  Image.Bits = Bitness::Bits64;
  Segment Code;
  Code.VA = 0x1000;
  Code.Flags = SegmentFlags::Readable | SegmentFlags::Executable;
  Code.Data = {0xff, 0xe0, 0xcc};
  Code.Size = Code.FileSz = Code.Data.size();
  Image.Segments.push_back(Code);
  auto &Frame = Image.ExceptionMetadata.Functions.emplace_back();
  Frame.CodeRange = {0x1000, 0x1002};
  Frame.Encoding = ExceptionEncoding::X64UnwindV1;
  Image.ExceptionMetadata.rebuildIndex();
  CEmitterOptions Options;
  Options.Format = Image.Format;
  Options.TheArch = Image.Arch;
  Options.Image = &Image;
  HighFunc F;
  F.Entry = Code.VA;
  F.Name = "forward_word";
  F.OriginalSize = Frame.CodeRange.size();
  F.ExceptionMetadata = Frame;
  F.ReturnType = NdType::makeInt(8);
  MedVar Reg;
  Reg.Kind = MedVar::Reg;
  Reg.TheArch = Arch::X64;
  Reg.RegOff = x86reg::RAX;
  Reg.Size = 8;
  auto Call = HighExpr::makeCall("indirect", 0, {});
  Call->IsIndirectCall = Call->IsTailCall = true;
  Call->CallSiteAddr = F.Entry;
  Call->IndirectTarget = HighExpr::makeVar(Reg);
  Call->Type = F.ReturnType;
  F.Body = {assign(F.Entry, 1, 0), result(F.Entry, local(1))};
  F.Body.front().Val = Call;
  auto Check = [&](bool Expected) {
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
    EXPECT_EQ(llvm::StringRef(Source).contains("__attribute__((naked))"),
              Expected)
        << Source;
    EXPECT_EQ(llvm::StringRef(Source).contains("__asm__(\"jmpq *%rax\")"),
              Expected)
        << Source;
  };
  Check(true);
  Image.Segments.front().Data[1] = 0xe1;
  Check(false);
  Image.Segments.front().Data[1] = 0xe0;
  ++Frame.CodeRange.End;
  Check(false);
  --Frame.CodeRange.End;
  Frame.PersonalityVA = 0x2100;
  Check(false);
  Frame.PersonalityVA = 0;
  Call->IndirectTarget->Var.RegOff = x86reg::RCX;
  Check(false);
  Call->IndirectTarget->Var.RegOff = x86reg::RAX;
  Call->IndirectTarget->Var.SSAVer = 1;
  Check(false);
  Call->IndirectTarget->Var.SSAVer = 0;
  Call->IsTailCall = false;
  Check(false);
  Call->IsTailCall = true;
  F.Body.insert(F.Body.begin(), assign(F.Entry, 2, 1));
  Check(false);
}

TEST(HighControlFlowSemantics, Win32PreciseMathRequiresTheImportedXMMCall) {
  const std::string Name = "_libm_sse2_log_precise";
  BinaryImage Image;
  Image.Format = BinaryFormat::COFF;
  Image.Arch = Arch::X86;
  Image.Bits = Bitness::Bits32;
  Image.Imports.push_back({"ucrtbase.dll", Name, 0, 0x5000});
  CEmitterOptions Options;
  Options.Format = Image.Format;
  Options.TheArch = Image.Arch;
  Options.Image = &Image;
  HighFunc F;
  F.Name = "apply_log";
  F.Entry = 0x1000;
  F.ReturnType = NdType::makeInt(16, false);
  auto Input = HighExpr::makeConst(1, 16);
  Input->Type = F.ReturnType;
  auto Call = HighExpr::makeCall(Name, 0x5000, {Input});
  Call->Type = F.ReturnType;
  F.Body = {result(0x1010, Call)};
  auto Check = [&](bool Expected) {
    std::string Source;
    llvm::raw_string_ostream OS(Source);
    ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
    EXPECT_EQ(llvm::StringRef(Source).contains(
                  "__asm__(\"__libm_sse2_log_precise\")"),
              Expected)
        << Source;
    EXPECT_EQ(llvm::StringRef(Source).contains("__attribute__((vectorcall))"),
              Expected);
    EXPECT_EQ(llvm::StringRef(Source).contains("target(\"sse2\")"), Expected);
  };
  Check(true);
  Call->CallAddr = 0x5100;
  Check(false);
  Call->CallAddr = 0x5000;
  Input->Type = NdType::makeInt(8, false);
  Check(false);
  Input->Type = F.ReturnType;
  Image.Imports.front().Module = "another.dll";
  Check(false);
  Image.Imports.push_back({"ucrtbase.dll", Name, 0, 0x5100});
  Check(false);
}

TEST(HighControlFlowSemantics, AFunctionReturningNoValueFoldsNoReturnedCall) {
  // reset(p): if (p == 0) j = x; else j = release(p); return j;  in a
  // function that returns no value (its tail call leaves release's result
  // in RAX for no reader): C returns nothing on either path.
  HighStmt Branch;
  Branch.Kind = StmtKind::IfElse;
  Branch.Addr = 0x1004;
  Branch.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(0, 8));
  Branch.Body = {assign(0x1008, 1, 5)};
  HighStmt Call;
  Call.Kind = StmtKind::Assign;
  Call.Addr = 0x100C;
  Call.Dst = local(1);
  Call.Val = HighExpr::makeCall("release", 0x2000, {local(0)});
  Call.Val->Type = NdType::makeInt(8);
  Branch.ElseBody = {Call};
  HighFunc F;
  F.Name = "reset";
  F.Entry = 0x1000;
  F.ReturnsNoValue = true;
  F.Body = {Branch, result(0x1010, local(1))};
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(HighCEmitter().emit({F}, Stream, {}));
  Stream.flush();
  const size_t Definition = Source.find("void reset(");
  ASSERT_NE(Definition, std::string::npos) << Source;
  const std::string Body = Source.substr(Definition);
  EXPECT_NE(Body.find("release("), std::string::npos) << Source;
  EXPECT_EQ(Body.find("return release("), std::string::npos) << Source;
  EXPECT_EQ(Body.find("return 5"), std::string::npos) << Source;
}

TEST(HighControlFlowSemantics, PhiCoalescingKeepsDistinctIncomingValues) {
  auto Reg = [](int Tag) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.Size = 8;
    V.RegOff = 0x10;
    V.RenameTag = Tag;
    V.TheArch = Arch::X64;
    return HighExpr::makeVar(V, NdType::makeInt(8));
  };
  auto Assign = [](va_t Addr, ExprPtr Dst, ExprPtr Val, bool Phi = false) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Addr = Addr;
    S.Dst = std::move(Dst);
    S.Val = std::move(Val);
    S.IsPhiCopy = Phi;
    return S;
  };
  for (bool ThroughCopy : {false, true}) {
    SCOPED_TRACE(ThroughCopy);
    auto A = Reg(1);
    auto B = Reg(2);
    MedVar P;
    P.Kind = MedVar::Param;
    P.Size = 8;
    auto Input = HighExpr::makeVar(P, NdType::makeInt(8));
    HighStmt If;
    If.Kind = StmtKind::If;
    If.Addr = 0x1000;
    If.Cond = Input;
    If.Body = {result(0x1004, HighExpr::makeBinop(NdOp::INT_ADD, A, B))};
    HighFunc F;
    F.Body = {If, Assign(0x1008, Reg(1), Input)};
    if (ThroughCopy)
      F.Body.push_back(Assign(0x100c, Reg(3), Reg(1), true));
    F.Body.push_back(Assign(0x1010, Reg(2), Reg(ThroughCopy ? 3 : 1), true));
    F.Body.push_back(result(0x1014, Reg(2)));
    coalesceHighPhiCopies(F);
    EXPECT_NE(highSourceLocalIdentity(A->Var), highSourceLocalIdentity(B->Var));
  }
}

TEST(HighControlFlowSemantics, PhiCopiesOfOneRegisterShareItsName) {
  // v1 = x; v2 = v1; L: v3 = v2 + 1; v2 = v3; if (v3 < x + 5) goto L;
  // return v3;  -- the PHI copies of one register never overlap the values
  // they copy, so all three versions become one local and the copies go.
  // A temporary copied into the register joins it too, and so does a
  // value of another register.  A version read after the other is
  // redefined, a copy of an unknown value, of a register nothing assigns, or
  // of a frame address stays.
  auto Reg = [](int Tag, unsigned Offset = 0x10) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.RegOff = Offset;
    V.Size = 8;
    V.TheArch = Arch::X64;
    V.RenameTag = static_cast<int16_t>(Tag);
    V.Id = 5000 + Tag;
    return HighExpr::makeVar(V, NdType::makeInt(8));
  };
  auto Input = [] {
    MedVar V;
    V.Kind = MedVar::Param;
    V.Size = 8;
    V.TheArch = Arch::X64;
    return HighExpr::makeVar(V, NdType::makeInt(8));
  };
  auto Set = [](va_t Address, ExprPtr Dst, ExprPtr Val, bool Phi = false) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Addr = Address;
    S.Dst = std::move(Dst);
    S.Val = std::move(Val);
    S.IsPhiCopy = Phi;
    return S;
  };
  auto Plus = [](ExprPtr A, uint64_t N) {
    return HighExpr::makeBinop(NdOp::INT_ADD, std::move(A),
                               HighExpr::makeConst(N, 8));
  };
  auto Names = [](const HighFunc &F) {
    std::set<int> Tags;
    walkStmts(F.Body, [&](const HighStmt &S) {
      forEachExpr(S, [&](const ExprPtr &E) {
        std::function<void(const ExprPtr &)> Visit = [&](const ExprPtr &X) {
          if (!X)
            return;
          if (X->Kind == ExprKind::Var && X->Var.Kind == MedVar::Reg &&
              X->Var.RenameTag >= 0)
            Tags.insert(X->Var.RenameTag);
          for (const auto &Operand : X->Operands)
            Visit(Operand);
        };
        Visit(E);
      });
    });
    return Tags;
  };
  {
    HighStmt Test;
    Test.Kind = StmtKind::If;
    Test.Addr = 0x1010;
    Test.Cond = HighExpr::makeBinop(NdOp::INT_LESS, Reg(3), Plus(Input(), 5));
    Test.Body = {jump(0x1014, 0x1008)};
    HighFunc F;
    F.Body = {Set(0x1000, Reg(1), Input()),
              Set(0x1004, Reg(2), Reg(1), true),
              Set(0x1008, Reg(3), Plus(Reg(2), 1)),
              Set(0x100c, Reg(2), Reg(3), true),
              Test,
              result(0x1018, Reg(3))};
    EXPECT_TRUE(coalesceHighPhiCopies(F));
    EXPECT_EQ(Names(F).size(), 1u);
    EXPECT_EQ(countKind(F, StmtKind::Nop), 2u);
    for (uint64_t X = 0; X < 4; ++X)
      EXPECT_EQ(execute(F, X), std::optional<uint64_t>(X + 5)) << X;
  }
  {
    // if (x < 3) { t7 = x + 2; v1 = t7; } else v1 = x; return v1;  -- copy
    // propagation left a temporary in the register's PHI copy; it joins the
    // register's local and takes its name.
    MedVar T;
    T.Kind = MedVar::Temp;
    T.Id = 7;
    T.Size = 8;
    T.TheArch = Arch::X64;
    auto Temp = [&] { return HighExpr::makeVar(T, NdType::makeInt(8)); };
    HighStmt Branch;
    Branch.Kind = StmtKind::IfElse;
    Branch.Addr = 0x1000;
    Branch.Cond =
        HighExpr::makeBinop(NdOp::INT_LESS, Input(), HighExpr::makeConst(3, 8));
    Branch.Body = {Set(0x1004, Temp(), Plus(Input(), 2)),
                   Set(0x1008, Reg(1), Temp(), true)};
    Branch.ElseBody = {Set(0x100c, Reg(1), Input(), true)};
    HighFunc F;
    F.Body = {Branch, result(0x1010, Reg(1))};
    EXPECT_TRUE(coalesceHighPhiCopies(F));
    EXPECT_EQ(countKind(F, StmtKind::Nop), 1u);
    walkStmts(F.Body, [&](const HighStmt &S) {
      forEachExpr(S, [&](const ExprPtr &E) {
        if (E && E->Kind == ExprKind::Var && E->Var.Kind == MedVar::Temp)
          EXPECT_EQ(E->Var.RenameTag, 1);
      });
    });
    for (uint64_t X = 0; X < 6; ++X)
      EXPECT_EQ(execute(F, X), std::optional<uint64_t>(X < 3 ? X + 2 : X)) << X;
  }
  {
    // v1 = x; v2 = v1; v2 = v2 + 1; return v2;  -- v2 is another register.
    HighFunc F;
    F.Body = {Set(0x1000, Reg(1), Input()),
              Set(0x1004, Reg(2, 0x18), Reg(1), true),
              Set(0x1008, Reg(2, 0x18), Plus(Reg(2, 0x18), 1)),
              result(0x100c, Reg(2, 0x18))};
    EXPECT_TRUE(coalesceHighPhiCopies(F));
    EXPECT_EQ(Names(F).size(), 1u);
    for (uint64_t X = 0; X < 4; ++X)
      EXPECT_EQ(execute(F, X), std::optional<uint64_t>(X + 1)) << X;
  }
  enum class Kept { ReadAfter, Unknown, Unassigned, Frame };
  for (Kept Kind :
       {Kept::ReadAfter, Kept::Unknown, Kept::Unassigned, Kept::Frame}) {
    SCOPED_TRACE(static_cast<int>(Kind));
    // v1 = x; v2 = v1; v2 = v2 + 1; return v1 + v2;
    ExprPtr First = Input();
    if (Kind == Kept::Unknown) {
      First = HighExpr::makeConst(0, 8);
      First->Kind = ExprKind::Undef;
    }
    if (Kind == Kept::Unassigned)
      First = Reg(9);
    HighFunc F;
    if (Kind == Kept::Frame) {
      MedVar Frame;
      Frame.Kind = MedVar::Reg;
      Frame.RegOff = getTargetRegInfo(Arch::X64).StackPointer;
      Frame.Size = 8;
      Frame.TheArch = Arch::X64;
      F.FrameSize = 64;
      First = HighExpr::makeBinop(NdOp::INT_SUB,
                                  HighExpr::makeVar(Frame, NdType::makeInt(8)),
                                  HighExpr::makeConst(16, 8));
    }
    const unsigned Second = 0x10;
    ExprPtr Returned =
        Kind == Kept::ReadAfter
            ? HighExpr::makeBinop(NdOp::INT_ADD, Reg(1), Reg(2, Second))
            : Reg(2, Second);
    F.Body = {Set(0x1000, Reg(1), First),
              Set(0x1004, Reg(2, Second), Reg(1), true),
              Set(0x1008, Reg(2, Second), Plus(Reg(2, Second), 1)),
              result(0x100c, Returned)};
    EXPECT_FALSE(coalesceHighPhiCopies(F));
    EXPECT_EQ(Names(F).size(), Kind == Kept::Unassigned ? 3u : 2u);
    if (Kind == Kept::ReadAfter)
      for (uint64_t X = 0; X < 4; ++X)
        EXPECT_EQ(execute(F, X), std::optional<uint64_t>(2 * X + 1)) << X;
  }
}

TEST(HighControlFlowSemantics, ASharedPredicateKeepsAnUnrelatedCall) {
  // The same input at both operands gives this small DAG billions of paths.
  // No node in the predicate calls observe, so the actual call must stay.
  ExprPtr Shared = local(0);
  for (int I = 0; I != 34; ++I)
    Shared = HighExpr::makeBinop(NdOp::INT_ADD, Shared, Shared);
  HighStmt Call;
  Call.Kind = StmtKind::Call;
  Call.CallExpr = HighExpr::makeCall("observe", 0x2000, {});
  Call.CallExpr->CallSiteAddr = 0x1004;
  HighStmt Inner;
  Inner.Kind = StmtKind::If;
  Inner.Cond = local(1);
  Inner.Body = {result(0x1010, local(0))};
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Cond = Shared;
  Outer.Body = {Call, Inner};
  HighFunc F;
  F.Body = {Outer, result(0x1030, local(1))};
  structureIfElse(F, 0);
  size_t Calls = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    if (S.CallExpr && S.CallExpr->CallTarget == "observe")
      ++Calls;
  });
  EXPECT_EQ(Calls, 1u);
}

TEST(HighControlFlowSemantics, JumpToANoReturnCallBecomesItsCopy) {
  // if (c) goto fail; v = 5; return v; fail: abort(); -- the failing path
  // ends in the call, as a return tail ends in its return.
  HighStmt Fail;
  Fail.Kind = StmtKind::Call;
  Fail.Addr = 0x1010;
  Fail.CallExpr = HighExpr::makeCall("abort", 0x5000, {});
  HighFunc F;
  F.Body = {conditional(0x1000, 0x1010), assign(0x1004, 1, 5),
            result(0x1008, local(1)), Fail};
  EXPECT_TRUE(duplicateSmallReturnTails(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  ASSERT_EQ(F.Body.front().Kind, StmtKind::If);
  ASSERT_EQ(F.Body.front().Body.size(), 1u);
  EXPECT_EQ(F.Body.front().Body[0].Kind, StmtKind::Call);
  EXPECT_EQ(F.Body.front().Body[0].CallExpr->CallTarget, "abort");
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(5));

  // A call that returns keeps the jump: its tail runs into what follows.
  F.Body.back().CallExpr = HighExpr::makeCall("observe", 0x5000, {});
  F.Body.front() = conditional(0x1000, 0x1010);
  EXPECT_FALSE(duplicateSmallReturnTails(F.Body));
}

namespace {
// v = c; while (1) { v = v - 1; if (v & 1) goto out; if (v & 2) break; }
// out: return v; -- optionally with the exit jump inside an inner loop.
HighFunc loopWithExitJump(bool InInnerLoop) {
  auto Copy = assign(0x1000, 1, 0);
  Copy.Val = local(0);
  auto Step = assign(0x1010, 1, 0);
  Step.Val =
      HighExpr::makeBinop(NdOp::INT_SUB, local(1), HighExpr::makeConst(1, 8));
  HighStmt Odd;
  Odd.Kind = StmtKind::If;
  Odd.Addr = 0x1014;
  Odd.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(1), HighExpr::makeConst(1, 8));
  Odd.Body = {jump(0x1018, 0x1030)};
  HighStmt Break;
  Break.Kind = StmtKind::Break;
  HighStmt Two;
  Two.Kind = StmtKind::If;
  Two.Addr = 0x101c;
  Two.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(1), HighExpr::makeConst(2, 8));
  Two.Body = {Break};
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Body = {Step, Odd, Two};
  if (InInnerLoop) {
    HighStmt Inner;
    Inner.Kind = StmtKind::While;
    Inner.Body = {Odd, Break};
    Loop.Body[1] = std::move(Inner);
  }
  HighFunc F;
  F.Body = {Copy, Loop, result(0x1030, local(1))};
  return F;
}
} // namespace

TEST(HighControlFlowSemantics, JumpToTheLoopFollowBecomesABreak) {
  HighFunc F = loopWithExitJump(false);
  const uint64_t Inputs[] = {3, 4, 8};
  const uint64_t Results[] = {2, 3, 7};
  EXPECT_TRUE(breakToTheLoopFollow(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  for (size_t I = 0; I < 3; ++I)
    EXPECT_EQ(execute(F, Inputs[I]), Results[I]) << Inputs[I];

  // A break inside an inner loop would leave only that loop.
  F = loopWithExitJump(true);
  EXPECT_FALSE(breakToTheLoopFollow(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::Goto), 1u);
  for (size_t I = 0; I < 3; ++I)
    EXPECT_EQ(execute(F, Inputs[I]), Results[I]) << Inputs[I];
}

TEST(HighControlFlowSemantics, CodeAfterALoopMovesToItsOnlyBreak) {
  // ... if (v & 2) break; } v = v + 100; out: return v; -- the addition runs
  // only after the break, so it can run there and let `goto out` break.
  HighFunc F = loopWithExitJump(false);
  auto Follow = assign(0x1020, 1, 0);
  Follow.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(100, 8));
  F.Body.insert(F.Body.begin() + 2, Follow);
  const uint64_t Inputs[] = {3, 4, 8};
  const uint64_t Results[] = {102, 3, 7};
  for (size_t I = 0; I < 3; ++I)
    ASSERT_EQ(execute(F, Inputs[I]), Results[I]) << Inputs[I];
  EXPECT_TRUE(breakToTheLoopFollow(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  EXPECT_EQ(F.Body.size(), 3u);
  for (size_t I = 0; I < 3; ++I)
    EXPECT_EQ(execute(F, Inputs[I]), Results[I]) << Inputs[I];

  // A label inside the code after the loop is another way in: it stays.
  F = loopWithExitJump(false);
  Follow.Addr = 0x1024;
  F.Body.insert(F.Body.begin() + 2, Follow);
  F.Body.push_back(jump(0x1040, 0x1024));
  EXPECT_FALSE(breakToTheLoopFollow(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::Goto), 2u);
}

namespace {
class CalleeSignatures : public DebugContext {
public:
  std::vector<FunctionSym> Functions;

  std::optional<FunctionSym> resolveFunction(va_t Addr) const override {
    for (const FunctionSym &F : Functions)
      if (F.Addr == Addr)
        return F;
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
  std::vector<FunctionSym> allFunctions() const override { return Functions; }
  bool hasInfo() const override { return true; }
};
} // namespace

TEST(HighControlFlowSemantics, DebugDeclaredNoReturnCalleeKeepsNoreturn) {
  // if (c) KeBugCheckEx(1, 2, 3, 4, 5); return 0; -- the statement writer
  // ends the path at the call, so the declaration from the debug signature
  // must not let C fall through it.
  FunctionSym Callee;
  Callee.Name = "KeBugCheckEx";
  Callee.Addr = 0x5000;
  Callee.ReturnType = NdType::makeInt(4);
  CalleeSignatures Dbg;
  Dbg.Functions = {Callee};
  std::vector<ExprPtr> Arguments;
  for (uint64_t I = 1; I <= 5; ++I)
    Arguments.push_back(HighExpr::makeConst(I, 8));
  HighStmt Check;
  Check.Kind = StmtKind::Call;
  Check.Addr = 0x1004;
  Check.CallExpr = HighExpr::makeCall("KeBugCheckEx", 0x5000, Arguments);
  HighStmt Test;
  Test.Kind = StmtKind::If;
  Test.Addr = 0x1000;
  Test.Cond = local(0);
  Test.Body = {Check};
  HighFunc F;
  F.Name = "checked";
  F.Entry = 0x1000;
  F.ReturnType = NdType::makeInt(8);
  F.Body = {Test, result(0x1008, HighExpr::makeConst(0, 8))};
  std::string Source;
  llvm::raw_string_ostream Stream(Source);
  ASSERT_TRUE(HighCEmitter().emit({F}, Stream, {}, &Dbg));
  Stream.flush();
  const size_t Declaration = Source.find("KeBugCheckEx(");
  ASSERT_NE(Declaration, std::string::npos) << Source;
  const size_t End = Source.find(";\n", Declaration);
  ASSERT_NE(End, std::string::npos) << Source;
  EXPECT_NE(Source.substr(Declaration, End - Declaration)
                .find("__attribute__((noreturn))"),
            std::string::npos)
      << Source;
}

TEST(HighControlFlowSemantics, ProvedNoReturnCalleeIsDeclaredNoreturn) {
  // if (c) bug_check_wrapper(1); return 0; -- no name list knows the callee,
  // but the call carries a proof that it never returns, so the statement
  // writer ends the path there and the declaration must say so too.
  for (bool NoReturn : {false, true}) {
    SCOPED_TRACE(NoReturn);
    HighStmt Check;
    Check.Kind = StmtKind::Call;
    Check.Addr = 0x1004;
    Check.CallExpr = HighExpr::makeCall("bug_check_wrapper", 0x5000,
                                        {HighExpr::makeConst(1, 8)});
    Check.CallExpr->DoesNotReturn = NoReturn;
    HighStmt Test;
    Test.Kind = StmtKind::If;
    Test.Addr = 0x1000;
    Test.Cond = local(0);
    Test.Body = {Check};
    HighFunc F;
    F.Name = "checked";
    F.Entry = 0x1000;
    F.ReturnType = NdType::makeInt(8);
    F.Body = {Test, result(0x1008, HighExpr::makeConst(0, 8))};
    std::string Source;
    llvm::raw_string_ostream Stream(Source);
    ASSERT_TRUE(HighCEmitter().emit({F}, Stream, {}));
    Stream.flush();
    const size_t Declaration = Source.find("bug_check_wrapper(");
    ASSERT_NE(Declaration, std::string::npos) << Source;
    const size_t End = Source.find(";\n", Declaration);
    ASSERT_NE(End, std::string::npos) << Source;
    EXPECT_EQ(Source.substr(Declaration, End - Declaration)
                      .find("__attribute__((noreturn))") != std::string::npos,
              NoReturn)
        << Source;
  }
}

TEST(HighControlFlowSemantics, MixedTerminationIsLocalToTheProvenCall) {
  // A reporting routine may return for a warning and stop for an error.
  // Neither encounter order nor the spelling of a discarded result can
  // turn the warning into a terminal call.
  for (auto Kind : {StmtKind::Call, StmtKind::Assign, StmtKind::ExprStmt})
    for (bool StopFirst : {false, true}) {
      SCOPED_TRACE(static_cast<int>(Kind));
      SCOPED_TRACE(StopFirst);
      auto Report = [&](bool Stop) {
        auto E = HighExpr::makeCall("report_status", 0x5000,
                                    {HighExpr::makeConst(Stop ? 9 : 0, 8)});
        E->DoesNotReturn = Stop;
        HighStmt S;
        S.Kind = Stop ? Kind : StmtKind::Call;
        S.Addr = Stop ? 0x1010 : 0x1020;
        if (S.Kind == StmtKind::Call)
          S.CallExpr = E;
        else {
          S.Val = E;
          if (S.Kind == StmtKind::Assign)
            S.Dst = local(1);
        }
        return S;
      };
      HighStmt Test;
      Test.Kind = StmtKind::If;
      Test.Addr = 0x1008;
      MedVar Arg;
      Arg.Kind = MedVar::Param;
      Arg.Size = 8;
      Arg.Id = 0;
      Test.Cond = HighExpr::makeVar(Arg);
      Test.Body = {Report(true)};
      HighFunc F;
      F.Name = "report";
      F.Params = {{"stop", NdType::makeInt(8, false)}};
      F.Entry = 0x1000;
      F.ReturnType = NdType::makeInt(8);
      F.Body = {Test, Report(false),
                result(0x1024, HighExpr::makeConst(42, 8))};
      if (!StopFirst)
        std::swap(F.Body[0], F.Body[1]);
      std::string Source;
      llvm::raw_string_ostream Stream(Source);
      ASSERT_TRUE(HighCEmitter().emit({F}, Stream, {}));
      Stream.flush();
      auto Decl = Source.find("report_status(");
      ASSERT_NE(Decl, std::string::npos) << Source;
      auto End = Source.find(';', Decl);
      ASSERT_NE(End, std::string::npos);
      EXPECT_EQ(Source.substr(Decl, End - Decl).find("noreturn"),
                std::string::npos)
          << Source;
      auto Choice = Source.find("if (", End);
      ASSERT_NE(Choice, std::string::npos) << Source;
      auto Stop = Source.find("__builtin_unreachable()");
      ASSERT_NE(Stop, std::string::npos) << Source;
      EXPECT_LT(Source.find("report_status(", Choice), Stop) << Source;
      EXPECT_LT(Stop, Source.find('}', Choice)) << Source;
      EXPECT_EQ(Source.find("__builtin_unreachable()", Stop + 1),
                std::string::npos)
          << Source;
      EXPECT_NE(Source.find("return ", Choice), std::string::npos) << Source;
    }
}

TEST(HighControlFlowSemantics, IndirectNoReturnEndsOnlyItsOwnPath) {
  // An indirect call has no declaration to carry a noreturn attribute.
  // The call can be a statement, a discarded result or an expression.
  MedVar Target;
  Target.Kind = MedVar::Param;
  Target.Id = 0;
  Target.Size = 8;
  for (StmtKind Kind : {StmtKind::Call, StmtKind::Assign, StmtKind::ExprStmt})
    for (bool NoReturn : {false, true}) {
      SCOPED_TRACE(static_cast<int>(Kind));
      SCOPED_TRACE(NoReturn);
      auto Call =
          HighExpr::makeCall("indirect", 0, {HighExpr::makeConst(7, 8)});
      Call->IsIndirectCall = true;
      Call->IndirectTarget = HighExpr::makeVar(Target);
      Call->DoesNotReturn = NoReturn;
      HighStmt Invoke;
      Invoke.Kind = Kind;
      Invoke.Addr = 0x1004;
      if (Kind == StmtKind::Call)
        Invoke.CallExpr = Call;
      else
        Invoke.Val = Call;
      if (Kind == StmtKind::Assign)
        Invoke.Dst = local(1);
      HighFunc F;
      F.Name = "checked";
      F.Entry = 0x1000;
      F.Params = {{"target", NdType::makeInt(8, false)}};
      F.ReturnType = NdType::makeInt(8);
      HighStmt Test;
      Test.Kind = StmtKind::If;
      Test.Addr = 0x1000;
      Test.Cond = HighExpr::makeVar(Target);
      Test.Body = {Invoke};
      F.Body = {Test, result(0x1008, HighExpr::makeConst(42, 8))};
      std::string Source;
      llvm::raw_string_ostream Stream(Source);
      ASSERT_TRUE(HighCEmitter().emit({F}, Stream, {}));
      Stream.flush();
      const size_t Arm = Source.find("if (");
      ASSERT_NE(Arm, std::string::npos) << Source;
      const size_t End = Source.find('}', Arm);
      ASSERT_NE(End, std::string::npos) << Source;
      const size_t Stop = Source.find("__builtin_unreachable()", Arm);
      const size_t Argument = Source.find("(uint64_t)7", Arm);
      ASSERT_LT(Argument, End) << Source;
      EXPECT_EQ(Stop != std::string::npos, NoReturn) << Source;
      if (NoReturn) {
        EXPECT_LT(Argument, Stop) << Source;
        EXPECT_LT(Stop, End) << Source;
        EXPECT_EQ(Source.find("__builtin_unreachable()", Stop + 1),
                  std::string::npos)
            << Source;
      }
      EXPECT_NE(Source.find("return ", End), std::string::npos) << Source;
    }
}

TEST(HighControlFlowSemantics, UnreachableCleanupDropsCodeAfterAJump) {
  // v = 1; goto X; v = 2; X: return v; -- nothing enters `v = 2`.
  HighFunc F;
  F.Body = {assign(0x1000, 1, 1), jump(0x1004, 0x1010), assign(0x1008, 1, 2),
            result(0x1010, local(1))};
  removeUnreachableCode(F.Body);
  ASSERT_EQ(F.Body.size(), 3u);
  EXPECT_EQ(F.Body[2].Kind, StmtKind::Return);
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(1));

  // A branch into the statement after the jump keeps it.
  auto Enter = conditional(0xffc, 0x1008);
  F.Body = {Enter, assign(0x1000, 1, 1), jump(0x1004, 0x1010),
            assign(0x1008, 1, 2), result(0x1010, local(1))};
  removeUnreachableCode(F.Body);
  EXPECT_EQ(F.Body.size(), 5u);
  EXPECT_EQ(execute(F, 1), std::optional<uint64_t>(2));
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(1));
}

TEST(HighControlFlowSemantics, UnreachableCleanupDistinguishesNestedBackedges) {
  for (bool Incoming : {false, true}) {
    HighFunc F;
    auto Island = conditional(0x1004, 0x1008);
    Island.Body = {assign(0x1008, 1, 2), conditional(0x100c, 0x1008)};
    if (Incoming)
      F.Body.push_back(conditional(0xffc, 0x1008));
    F.Body.push_back(jump(0x1000, 0x1010));
    F.Body.push_back(std::move(Island));
    F.Body.push_back(result(0x1010, HighExpr::makeConst(7, 8)));
    removeUnreachableCode(F.Body);
    EXPECT_EQ(F.Body.size(), Incoming ? 4u : 2u);
    expectUniqueGotoTargets(F);
    EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(7));
  }
}

TEST(HighControlFlowSemantics, ImpliedGuardsKeepTheComparedBits) {
  // A low-word zero does not imply the whole word is zero. Conversely
  // a nonzero full word says nothing about the low word. Losing the nested
  // test here can turn an early loop continue into an unconditional one.
  auto Nested = [](ExprPtr First, ExprPtr Second, bool FromField = false) {
    HighStmt Inner;
    Inner.Kind = StmtKind::If;
    Inner.Cond = std::move(Second);
    Inner.Body = {result(0x1010, HighExpr::makeConst(1, 4))};
    HighStmt Outer;
    Outer.Kind = StmtKind::If;
    Outer.Cond = std::move(First);
    Outer.Body = {Inner, result(0x1020, HighExpr::makeConst(2, 4))};
    HighFunc F;
    F.Body = {Outer, result(0x1030, HighExpr::makeConst(3, 4))};
    if (FromField) {
      HighStmt Read;
      Read.Kind = StmtKind::Assign;
      Read.Dst = local(0);
      Read.Val =
          HighExpr::makeLoad(HighExpr::makeBinop(NdOp::INT_ADD, local(1),
                                                 HighExpr::makeConst(8, 8)),
                             NdType::makeInt(8));
      F.Body.insert(F.Body.begin(), Read);
    }
    invertSkipGotos(F);
    return F;
  };
  auto Count = [](const HighFunc &F) {
    unsigned Tests = 0;
    walkStmts(F.Body, [&](const HighStmt &S) { Tests += bool(S.Cond); });
    return Tests;
  };
  for (NdOp Op : {NdOp::INT_EQUAL, NdOp::INT_NOTEQUAL, NdOp::INT_SLESS}) {
    SCOPED_TRACE(static_cast<int>(Op));
    auto Test = [&](ExprPtr X) {
      auto Zero = HighExpr::makeConst(0, X->Type->Size);
      return HighExpr::makeBinop(Op, std::move(X), std::move(Zero));
    };
    auto Whole = local(0);
    auto Low =
        HighExpr::makeBinop(NdOp::SUBBYTES, Whole, HighExpr::makeConst(0, 4));
    Low->Type = NdType::makeInt(4);
    auto View = local(0);
    View->Var.Size = 4;
    View->Type = Low->Type;
    auto Cast = std::make_shared<HighExpr>();
    Cast->Kind = ExprKind::Cast;
    Cast->CastTo = Cast->Type = Low->Type;
    Cast->Operands = {Whole};
    for (bool Reverse : {false, true}) {
      SCOPED_TRACE(Reverse);
      auto Guards = [&](const ExprPtr &Part, bool FromField = false) {
        return Reverse ? Nested(Test(Whole), Test(Part), FromField)
                       : Nested(Test(Part), Test(Whole), FromField);
      };
      EXPECT_EQ(Count(Guards(View)), 2u);
      EXPECT_EQ(Count(Guards(View, true)), 2u);
      EXPECT_EQ(Count(Guards(Cast)), 2u);
      auto F = Guards(Low);
      EXPECT_EQ(Count(F), 2u);
      if (Op != NdOp::INT_SLESS) {
        const bool Enter =
            Reverse ? Op == NdOp::INT_NOTEQUAL : Op == NdOp::INT_EQUAL;
        EXPECT_EQ(execute(F, UINT64_C(1) << 32), Enter ? 2u : 3u);
      }
    }
    auto Wide = HighExpr::makeUnary(NdOp::INT_ZEXT, Low);
    Wide->Type = Whole->Type;
    EXPECT_EQ(Count(Nested(Test(Low), Test(Wide))),
              Op == NdOp::INT_SLESS ? 2u : 1u);
  }
}

TEST(HighControlFlowSemantics, ImpliedGuardsPreserveSeparateObservations) {
  // A second evaluation can observe another value even when the two guards
  // share an expression node. Two tests of a captured scalar can coalesce.
  auto Add = HighExpr::makeBinop(NdOp::ATOMIC_ADD, local(0),
                                 HighExpr::makeConst(1, 8));
  Add->MemoryOrdering = NdMemoryOrdering::SequentiallyConsistent;
  auto Read = HighExpr::makeLoad(local(0), NdType::makeInt(8),
                                 NdMemoryOrdering::Acquire);
  auto Segment =
      HighExpr::makeLoad(local(0), NdType::makeInt(8), NdMemoryOrdering::None,
                         NdMemoryAddressSpace::X86GS);
  for (const ExprPtr &Input : {Add, Read, Segment, local(1)}) {
    HighFunc F;
    HighStmt Inner;
    Inner.Kind = StmtKind::If;
    Inner.Cond =
        HighExpr::makeBinop(NdOp::INT_EQUAL, Input, HighExpr::makeConst(0, 8));
    Inner.Body = {result(0x1010, HighExpr::makeConst(1, 4))};
    HighStmt Outer = Inner;
    Outer.Body = {Inner, result(0x1020, HighExpr::makeConst(2, 4))};
    F.Body = {Outer, result(0x1030, HighExpr::makeConst(3, 4))};
    invertSkipGotos(F);
    size_t Conditions = 0;
    walkStmts(F.Body, [&](const HighStmt &S) { Conditions += bool(S.Cond); });
    EXPECT_EQ(Conditions, Input->Kind == ExprKind::Var ? 1u : 2u);
  }
}

TEST(HighControlFlowSemantics, ConditionalWithoutJumpsStillFoldsItsEmptyArm) {
  HighStmt Branch;
  Branch.Kind = StmtKind::IfElse;
  Branch.Cond = local(0);
  Branch.ElseBody = {assign(0x1010, 1, 17)};
  HighFunc F;
  F.Body = {assign(0x1000, 1, 3), Branch, result(0x1020, local(1))};
  const auto Check = [&] {
    EXPECT_EQ(execute(F, 0), 17u);
    EXPECT_EQ(execute(F, 1), 3u);
  };
  Check();
  reduceSingleUseGotos(F.Body, /*SpliceRegions=*/true);
  Check();
  ASSERT_EQ(F.Body.size(), 3u);
  EXPECT_EQ(F.Body[1].Kind, StmtKind::If);
  EXPECT_EQ(F.Body[1].Body.size(), 1u);
  EXPECT_TRUE(F.Body[1].ElseBody.empty());
}

TEST(HighControlFlowSemantics,
     OnlyJumpInACaseDefaultOrHandlerStillFallsThrough) {
  HighStmt Group;
  Group.Kind = StmtKind::Block;
  Group.Addr = 0x1010;
  Group.Body = {assign(0x1010, 1, 7), jump(0x1014, 0x1020)};
  const std::vector<HighStmt> Path = {Group, result(0x1020, local(1))};
  const auto Check = [&](HighStmt Owner) {
    std::vector<HighStmt> Body = {std::move(Owner)};
    // The dispatcher also enters the jump. Its address must survive.
    ASSERT_TRUE(
        reduceSingleUseGotos(Body, /*SpliceRegions=*/true, {0x1014, 0x1020}));
    unsigned Anchors = 0;
    walkStmts(Body, [&](const HighStmt &S) {
      EXPECT_NE(S.Kind, StmtKind::Goto);
      if (S.Addr == 0x1014) {
        EXPECT_EQ(S.Kind, StmtKind::Block);
        EXPECT_TRUE(S.Body.empty());
        ++Anchors;
      }
    });
    EXPECT_EQ(Anchors, 1u);
  };

  HighStmt Switch;
  Switch.Kind = StmtKind::Switch;
  Switch.SwitchExpr = local(0);
  Switch.Cases.push_back({1, Path});
  Check(Switch);
  Switch.DefaultBody = std::move(Switch.Cases.front().Body);
  Switch.Cases.front().Body = {result(0x1030, local(0))};
  Check(Switch);

  HighStmt Try;
  Try.Kind = StmtKind::SEHTry;
  Try.Body = {result(0x1030, local(0))};
  Try.EHClauses.emplace_back();
  Try.EHClauses.front().HandlerVA = Group.Addr;
  Try.EHClauseBodies = {Path};
  Check(Try);
}

TEST(HighControlFlowSemantics,
     NestedFallthroughArmsKeepOnlyTheirOwnStatements) {
  constexpr unsigned Guards = 128;
  constexpr va_t Join = 0x2000;
  HighStmt Region;
  Region.Kind = StmtKind::Block;
  for (unsigned I = 0; I < Guards; ++I) {
    Region.Body.push_back(assign(0, 1, I));
    HighStmt Guard;
    Guard.Kind = StmtKind::If;
    Guard.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(0),
                                     HighExpr::makeConst(I, 8));
    if (I % 2 == 0)
      Guard.Body.push_back(assign(0, 1, Guards + I));
    Guard.Body.push_back(jump(0, Join));
    Region.Body.push_back(std::move(Guard));
  }
  Region.Body.push_back(assign(0, 1, 2 * Guards));
  HighFunc F;
  F.Body.push_back(std::move(Region));
  F.Body.push_back(result(Join, local(1)));

  const auto RetainedSlots = [&] {
    size_t Slots = F.Body.capacity();
    walkStmts(F.Body, [&](const HighStmt &S) {
      Slots += S.Body.capacity() + S.ElseBody.capacity();
    });
    return Slots;
  };
  const size_t OriginalSlots = RetainedSlots();
  const auto Check = [&] {
    for (unsigned I = 0; I <= Guards; ++I) {
      const unsigned Expected = I % 2 == 0 ? Guards + I : I;
      EXPECT_EQ(execute(F, I, true), Expected) << I;
    }
  };
  Check();
  ASSERT_TRUE(reduceSingleUseGotos(F.Body, /*SpliceRegions=*/true));
  Check();
  // An enclosing guard used to retain space for every subsequent statement
  // even after its suffix had moved into a nested arm.
  EXPECT_LE(RetainedSlots(), 4 * OriginalSlots);
}

TEST(HighControlFlowSemantics, GuardWithAnEarlyExitStillJoinsTheElseArm) {
  // { if (c & 1) { if (c & 2) { v = 1; goto F; } return 7; } v = 2; }
  // F: return v; -- the early return turns inside out, so the jump ends the
  // outer arm and the join becomes an else arm.
  auto Bit = [](uint64_t Mask) {
    return HighExpr::makeBinop(NdOp::INT_AND, local(0),
                               HighExpr::makeConst(Mask, 8));
  };
  HighStmt Inner;
  Inner.Kind = StmtKind::If;
  Inner.Addr = 0x1004;
  Inner.Cond = Bit(2);
  Inner.Body = {assign(0x1008, 1, 1), jump(0x100c, 0x1020)};
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Addr = 0x1000;
  Outer.Cond = Bit(1);
  Outer.Body = {Inner, result(0x1010, HighExpr::makeConst(7, 8))};
  HighStmt Region;
  Region.Kind = StmtKind::Block;
  Region.Body = {Outer, assign(0x1018, 1, 2)};
  HighFunc F;
  F.Body = {Region, result(0x1020, local(1))};
  const uint64_t Inputs[] = {0, 1, 2, 3};
  const uint64_t Results[] = {2, 7, 2, 1};
  for (size_t I = 0; I < 4; ++I)
    ASSERT_EQ(execute(F, Inputs[I]), Results[I]) << Inputs[I];
  EXPECT_TRUE(reduceSingleUseGotos(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  for (size_t I = 0; I < 4; ++I)
    EXPECT_EQ(execute(F, Inputs[I]), Results[I]) << Inputs[I];

  // Another way into the early exit keeps its position.
  F.Body = {Region, result(0x1020, local(1))};
  F.Body.push_back(jump(0x1030, 0x1010));
  reduceSingleUseGotos(F.Body);
  EXPECT_EQ(countKind(F, StmtKind::Goto), 2u);
}

TEST(HighControlFlowSemantics,
     SummarizedCallTakesNoStackSlotsPastItsRegisters) {
  // The callee reads only RCX and no incoming stack slot. A store to the
  // first outgoing stack slot before the call belongs to something else, so
  // it neither becomes a fifth argument nor turns RDX, R8 and R9 into
  // arguments.
  const auto &TRI = getTargetRegInfo(Arch::X64);
  MedFunc F;
  F.Entry = 0x1000;
  F.Name = "one_register_callee";
  F.ReturnType = NdType::makeInt(8, false);
  F.CC = CallingConv::Win64;
  MedVar Sp;
  Sp.Kind = MedVar::Reg;
  Sp.TheArch = Arch::X64;
  Sp.Id = 30;
  Sp.SSAVer = 1;
  Sp.Size = 8;
  Sp.RegOff = TRI.StackPointer;
  MedVar Slot;
  Slot.Kind = MedVar::Temp;
  Slot.Id = 40;
  Slot.SSAVer = 1;
  Slot.Size = 8;
  MedVar Result;
  Result.Kind = MedVar::Reg;
  Result.TheArch = Arch::X64;
  Result.Id = 20;
  Result.SSAVer = 1;
  Result.Size = 8;
  Result.RegOff = TRI.IntReturnReg;
  F.Blocks.resize(1);
  F.Blocks[0].Id = 0;
  F.Blocks[0].StartAddr = 0x1000;
  F.Blocks[0].EndAddr = 0x1040;
  MedOp Address =
      operation(NdOp::INT_ADD, 0x1000, Slot, {Sp, MedVar::makeConst(0x20, 8)});
  MedOp Store =
      operation(NdOp::STORE, 0x1004, {}, {Slot, MedVar::makeConst(5, 8)});
  MedOp Call =
      operation(NdOp::CALL, 0x1010, Result,
                {MedVar::makeConst(0x3000, 8), MedVar::makeConst(7, 8)});
  Call.CalleeRegisterArgs = 1;
  Call.CalleeStackArgs = 0;
  F.Blocks[0].Ops = {Address, Store, Call,
                     operation(NdOp::RETURN, 0x1020, {}, {Result})};
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::COFF;
  MedToHighConverter Converter;
  Converter.setBinaryImage(&Img);
  const auto High = Converter.convert(F, Arch::X64);
  const HighExpr *Found = nullptr;
  walkStmts(High.Body, [&](const HighStmt &S) {
    forEachExpr(S, [&](const ExprPtr &E) {
      std::function<void(const HighExpr &)> Walk = [&](const HighExpr &N) {
        if (N.Kind == ExprKind::Call && N.CallAddr == 0x3000)
          Found = &N;
        N.forEachChildExpr([&](const ExprPtr &C) { Walk(*C); });
      };
      if (E)
        Walk(*E);
    });
  });
  ASSERT_NE(Found, nullptr);
  ASSERT_EQ(Found->Operands.size(), 1u);
  ASSERT_EQ(Found->Operands[0]->Kind, ExprKind::Const);
  EXPECT_EQ(Found->Operands[0]->ConstVal, 7u);
}

TEST(HighControlFlowSemantics,
     ACallReadsTheWholeRegisterPastItsPredecessorsLowSync) {
  // linux_server loads a format with `lea rsi, [rip + s]` in the block
  // before its call to a va_start forwarder, and SSA syncs ESI with the
  // address's low bytes at a later instruction.  The call finds its named
  // parameter in RSI through its predecessor, whose last write of the
  // register is that sync, and passed its low four bytes,
  // `(int32_t)("...")`.
  const auto &TRI = getTargetRegInfo(Arch::X64);
  auto Reg = [&](int Id, uint64_t RegOff, uint16_t Size) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.TheArch = Arch::X64;
    V.Id = Id;
    V.SSAVer = 1;
    V.Size = Size;
    V.RegOff = RegOff;
    return V;
  };
  const uint64_t Rdi = TRI.IntParamRegs[0], Rsi = TRI.IntParamRegs[1];
  MedVar Address;
  Address.Kind = MedVar::Temp;
  Address.TheArch = Arch::X64;
  Address.Id = 116;
  Address.SSAVer = 3;
  Address.Size = 8;
  const MedVar Format = MedVar::makeConst(0x48A5CA, 8);
  MedVar Result = Reg(20, TRI.IntReturnReg, 8);
  MedFunc F;
  F.Entry = 0x1000;
  F.Name = "format_in_predecessor";
  F.ReturnType = NdType::makeInt(8, false);
  // Block 0 branches on its first argument, so it ends no straight line
  // the call's block could join.
  const MedVar Flag = Reg(41, Rdi, 1);
  F.Blocks.resize(3);
  F.Blocks[0].Id = 0;
  F.Blocks[0].StartAddr = 0x1000;
  F.Blocks[0].EndAddr = 0x1010;
  F.Blocks[0].Succs = {1, 2};
  MedOp Sync = operation(NdOp::SUBBYTES, 0x1007, Reg(31, Rsi, 4),
                         {Format, MedVar::makeConst(0, 4)});
  Sync.OriginSeq = -1;
  F.Blocks[0].Ops = {operation(NdOp::COPY, 0x1000, Address, {Format}),
                     operation(NdOp::COPY, 0x1000, Reg(30, Rsi, 8), {Format}),
                     Sync,
                     operation(NdOp::COND_BR, 0x100C, {},
                               {MedVar::makeConst(0x1020, 8), Flag})};
  F.Blocks[1].Id = 1;
  F.Blocks[1].StartAddr = 0x1010;
  F.Blocks[1].EndAddr = 0x1020;
  F.Blocks[1].Preds = {0};
  MedOp Call =
      operation(NdOp::CALL, 0x1012, Result, {MedVar::makeConst(0x3000, 8)});
  Call.CalleeRegisterArgs = 2;
  Call.CalleeStackArgs = 0;
  F.Blocks[1].Ops = {
      operation(NdOp::COPY, 0x1010, Reg(40, Rdi, 8), {MedVar::makeConst(0, 8)}),
      Call, operation(NdOp::RETURN, 0x1017, {}, {Result})};
  F.Blocks[2].Id = 2;
  F.Blocks[2].StartAddr = 0x1020;
  F.Blocks[2].EndAddr = 0x1024;
  F.Blocks[2].Preds = {0};
  F.Blocks[2].Ops = {
      operation(NdOp::RETURN, 0x1020, {}, {MedVar::makeConst(0, 8)})};
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::ELF;
  // The callee is a va_start forwarder whose two named parameters are its
  // first integer registers: a call passes them as they reach it.
  const std::map<va_t, VariadicVectorCallee> Forwarders{{0x3000, {0, 2}}};
  MedToHighConverter Converter;
  Converter.setBinaryImage(&Img);
  Converter.setVariadicVectorCallees(&Forwarders);
  const auto High = Converter.convert(F, Arch::X64);
  const HighExpr *Found = nullptr;
  walkStmts(High.Body, [&](const HighStmt &S) {
    forEachExpr(S, [&](const ExprPtr &E) {
      std::function<void(const HighExpr &)> Walk = [&](const HighExpr &N) {
        if (N.Kind == ExprKind::Call && N.CallAddr == 0x3000)
          Found = &N;
        N.forEachChildExpr([&](const ExprPtr &C) { Walk(*C); });
      };
      if (E)
        Walk(*E);
    });
  });
  ASSERT_NE(Found, nullptr);
  ASSERT_GE(Found->Operands.size(), 2u);
  ASSERT_TRUE(Found->Operands[1] && Found->Operands[1]->Type);
  EXPECT_EQ(Found->Operands[1]->Type->Size, 8);
}

TEST(HighControlFlowSemantics, RegisterJoinsRespectEntryValuesInEitherOrder) {
  for (auto Architecture : {Arch::X64, Arch::AArch64})
    for (bool Reverse : {false, true})
      for (unsigned Input : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u}) {
        SCOPED_TRACE(static_cast<int>(Architecture));
        SCOPED_TRACE(Reverse);
        SCOPED_TRACE(Input);
        const auto &TRI = getTargetRegInfo(Architecture);
        auto Register = [&](int Id, int Version, uint16_t Bytes) {
          MedVar V;
          V.Kind = MedVar::Reg;
          V.TheArch = Architecture;
          V.Id = Id;
          V.SSAVer = Version;
          V.Size = Bytes;
          V.RegOff = TRI.IntParamRegs[0];
          return V;
        };
        MedFunc F;
        F.Blocks.resize(3);
        for (int I = 0; I < 3; ++I)
          F.Blocks[I].Id = I;
        F.Blocks[0].Succs = {1};
        F.Blocks[1].Preds = {0, 2};
        F.Blocks[1].Succs = {2};
        F.Blocks[2].Preds = {1};
        F.Blocks[2].Succs = {1};
        PhiNode Low, Whole;
        Low.Output = Register(10, 3, 4);
        Low.Args = {{0, MedVar::makeConst(7, 4)}, {2, Low.Output}};
        Whole.Output = Register(11, 3, 8);
        Whole.Args = {{0, MedVar::makeConst(0x100000007, 8)},
                      {2, Whole.Output}};
        const bool Incoming = Input == 1 || Input == 2 || Input == 4 ||
                              Input == 5 || Input == 6 || Input == 8;
        if (Input == 1 || Input == 3 || Input == 7 || Input == 8)
          Whole.Args[0].second = Register(11, 0, 8);
        if (Input == 7 || Input == 8) {
          auto Param = Register(11, 0, Input == 7 ? 8 : 4);
          Param.Kind = MedVar::Param;
          F.Params = {Param};
        }
        if (Input == 2)
          Whole.Args[0].second = MedVar::makeUnspecified(8, Architecture);
        if (Input == 3)
          F.Blocks[0].Ops = {operation(NdOp::COPY, 0x1000, Register(11, 0, 8),
                                       {MedVar::makeConst(0x100000007, 8)})};
        if (Input == 4) {
          PhiNode Nested;
          Nested.Output = Register(11, 2, 8);
          Nested.Args = {{1, Register(11, 0, 8)}};
          F.Blocks[2].Phis = {Nested};
          Whole.Args[1].second = Nested.Output;
        }
        if (Input == 5)
          Whole.ExceptionalEntry = MedVar::makeUnspecified(8, Architecture);
        if (Input == 6)
          Whole.Args[0].first = 99;
        auto &Join = F.Blocks[1];
        Join.Phis = Reverse ? std::vector<PhiNode>{Whole, Low}
                            : std::vector<PhiNode>{Low, Whole};
        auto Read = Low.Output;
        Read.Kind = MedVar::Temp;
        Read.Id = 20;
        Join.Ops = {operation(NdOp::COPY, 0x1100, Read, {Low.Output})};
        const auto *Chosen =
            detail::registerPhi(F, Join, TRI.IntParamRegs[0], TRI);
        ASSERT_NE(Chosen, nullptr);
        EXPECT_EQ(Chosen->Output.Size, Incoming ? 4 : 8);
      }
}

TEST(HighControlFlowSemantics, ACallReadsTheWholeRegistersJoin) {
  // sed's cross-jumped `__fprintf_chk` call: two paths load a format into
  // RDX and jump to the shared call, whose block reads EDX first.  The join
  // keeps a phi of EDX beside RDX's, and the call took the EDX phi for its
  // argument, the format's low four bytes (`v45 = (int32_t)("%s%c")`).
  const auto &TRI = getTargetRegInfo(Arch::X64);
  auto Reg = [&](int Id, int Version, uint64_t RegOff, uint16_t Size) {
    MedVar V;
    V.Kind = MedVar::Reg;
    V.TheArch = Arch::X64;
    V.Id = Id;
    V.SSAVer = Version;
    V.Size = Size;
    V.RegOff = RegOff;
    return V;
  };
  const uint64_t Rdi = TRI.IntParamRegs[0], Rsi = TRI.IntParamRegs[1],
                 Rdx = TRI.IntParamRegs[2];
  MedFunc F;
  F.Entry = 0x1000;
  F.Name = "shared_format_call";
  F.ReturnType = NdType::makeInt(8, false);
  F.Blocks.resize(4);
  F.Blocks[0].Id = 0;
  F.Blocks[0].StartAddr = 0x1000;
  F.Blocks[0].EndAddr = 0x1004;
  F.Blocks[0].Succs = {1, 2};
  F.Blocks[0].Ops = {
      operation(NdOp::COND_BR, 0x1000, {},
                {MedVar::makeConst(0x1020, 8), Reg(10, 0, Rdi, 1)})};
  for (int I : {1, 2}) {
    MedBlock &B = F.Blocks[I];
    B.Id = I;
    B.StartAddr = 0x1000 + 0x10 * I;
    B.EndAddr = B.StartAddr + 0x10;
    B.Preds = {0};
    B.Succs = {3};
    const MedVar Format = MedVar::makeConst(0x4000 + 0x10 * I, 8);
    MedOp Sync = operation(NdOp::SUBBYTES, B.StartAddr + 4, Reg(31, I, Rdx, 4),
                           {Format, MedVar::makeConst(0, 4)});
    Sync.OriginSeq = -1;
    B.Ops = {operation(NdOp::COPY, B.StartAddr, Reg(30, I, Rdx, 8), {Format}),
             Sync,
             operation(NdOp::BRANCH, B.StartAddr + 8, {},
                       {MedVar::makeConst(0x1030, 8)})};
  }
  MedBlock &Join = F.Blocks[3];
  Join.Id = 3;
  Join.StartAddr = 0x1030;
  Join.EndAddr = 0x1040;
  Join.Preds = {1, 2};
  PhiNode Low, Whole;
  Low.Output = Reg(31, 3, Rdx, 4);
  Low.Args = {{1, Reg(31, 1, Rdx, 4)}, {2, Reg(31, 2, Rdx, 4)}};
  Whole.Output = Reg(30, 3, Rdx, 8);
  Whole.Args = {{1, Reg(30, 1, Rdx, 8)}, {2, Reg(30, 2, Rdx, 8)}};
  Join.Phis = {Low, Whole};
  MedVar Sum;
  Sum.Kind = MedVar::Temp;
  Sum.TheArch = Arch::X64;
  Sum.Id = 50;
  Sum.SSAVer = 1;
  Sum.Size = 4;
  MedVar Result = Reg(20, 1, TRI.IntReturnReg, 8);
  MedOp Call =
      operation(NdOp::CALL, 0x1038, Result, {MedVar::makeConst(0x3000, 8)});
  Call.CalleeRegisterArgs = 3;
  Call.CalleeStackArgs = 0;
  Join.Ops = {
      operation(NdOp::INT_ADD, 0x1030, Sum,
                {Reg(31, 3, Rdx, 4), MedVar::makeConst(1, 4)}),
      operation(NdOp::STORE, 0x1032, {}, {MedVar::makeConst(0x5000, 8), Sum}),
      operation(NdOp::COPY, 0x1034, Reg(40, 1, Rdi, 8),
                {MedVar::makeConst(0, 8)}),
      operation(NdOp::COPY, 0x1036, Reg(41, 1, Rsi, 8),
                {MedVar::makeConst(2, 8)}),
      Call,
      operation(NdOp::RETURN, 0x103C, {}, {Result})};
  BinaryImage Img;
  Img.Arch = Arch::X64;
  Img.Format = BinaryFormat::ELF;
  // The callee is variadic like `__fprintf_chk`: a call passes its named
  // parameters as they reach it.
  const std::map<va_t, VariadicVectorCallee> Variadic{{0x3000, {0, 3}}};
  MedToHighConverter Converter;
  Converter.setBinaryImage(&Img);
  Converter.setVariadicVectorCallees(&Variadic);
  const auto High = Converter.convert(F, Arch::X64);
  const HighExpr *Found = nullptr;
  walkStmts(High.Body, [&](const HighStmt &S) {
    forEachExpr(S, [&](const ExprPtr &E) {
      std::function<void(const HighExpr &)> Walk = [&](const HighExpr &N) {
        if (N.Kind == ExprKind::Call && N.CallAddr == 0x3000)
          Found = &N;
        N.forEachChildExpr([&](const ExprPtr &C) { Walk(*C); });
      };
      if (E)
        Walk(*E);
    });
  });
  ASSERT_NE(Found, nullptr);
  ASSERT_GE(Found->Operands.size(), 3u);
  ASSERT_TRUE(Found->Operands[2] && Found->Operands[2]->Type);
  EXPECT_EQ(Found->Operands[2]->Type->Size, 8);
}

TEST(HighControlFlowSemantics,
     SummarizedCallPassesZeroInRegistersItNeverReads) {
  // The callee reads RCX and its sixth argument, so RDX, R8, R9 and the
  // fifth slot keep their positions.  It reads none of those registers:
  // the RDX an earlier block set for something else is not passed as one.
  // Through a dispatcher the count says only which registers the caller
  // set, so the RDX reaching the call is still passed.
  const auto &TRI = getTargetRegInfo(Arch::X64);
  auto Arguments = [&](NdOp Opcode) {
    MedFunc F;
    F.Entry = 0x1000;
    F.Name = "sixth_argument_callee";
    F.ReturnType = NdType::makeInt(8, false);
    F.CC = CallingConv::Win64;
    auto Reg = [&](int Id, uint64_t RegOff) {
      MedVar V;
      V.Kind = MedVar::Reg;
      V.TheArch = Arch::X64;
      V.Id = Id;
      V.SSAVer = 1;
      V.Size = 8;
      V.RegOff = RegOff;
      return V;
    };
    auto Temp = [](int Id) {
      MedVar V;
      V.Kind = MedVar::Temp;
      V.Id = Id;
      V.SSAVer = 1;
      V.Size = 8;
      return V;
    };
    const MedVar Sp = Reg(30, TRI.StackPointer);
    const MedVar Rdx = Reg(31, TRI.integerParamRegs(BinaryFormat::COFF)[1]);
    const MedVar Result = Reg(20, TRI.IntReturnReg);
    F.Blocks.resize(2);
    F.Blocks[0].Id = 0;
    F.Blocks[0].StartAddr = 0x1000;
    F.Blocks[0].EndAddr = 0x1004;
    F.Blocks[0].Succs = {1};
    F.Blocks[0].Ops = {
        operation(NdOp::COPY, 0x1000, Rdx, {MedVar::makeConst(9, 8)})};
    F.Blocks[1].Id = 1;
    F.Blocks[1].StartAddr = 0x1004;
    F.Blocks[1].EndAddr = 0x1040;
    F.Blocks[1].Preds = {0};
    MedOp Call = operation(Opcode, 0x1010, Result,
                           {Opcode == NdOp::CALL ? MedVar::makeConst(0x3000, 8)
                                                 : Reg(32, TRI.IntReturnReg),
                            MedVar::makeConst(7, 8)});
    Call.CalleeRegisterArgs = 1;
    Call.CalleeStackArgs = 6;
    F.Blocks[1].Ops = {
        operation(NdOp::INT_ADD, 0x1004, Temp(40),
                  {Sp, MedVar::makeConst(0x20, 8)}),
        operation(NdOp::STORE, 0x1006, {}, {Temp(40), MedVar::makeConst(5, 8)}),
        operation(NdOp::INT_ADD, 0x1008, Temp(41),
                  {Sp, MedVar::makeConst(0x28, 8)}),
        operation(NdOp::STORE, 0x100a, {}, {Temp(41), MedVar::makeConst(6, 8)}),
        Call,
        operation(NdOp::STORE, 0x1014, {}, {Temp(41), Rdx}),
        operation(NdOp::RETURN, 0x1020, {}, {Result})};
    BinaryImage Img;
    Img.Arch = Arch::X64;
    Img.Format = BinaryFormat::COFF;
    MedToHighConverter Converter;
    Converter.setBinaryImage(&Img);
    const auto High = Converter.convert(F, Arch::X64);
    const HighExpr *Found = nullptr;
    walkStmts(High.Body, [&](const HighStmt &S) {
      forEachExpr(S, [&](const ExprPtr &E) {
        std::function<void(const HighExpr &)> Walk = [&](const HighExpr &N) {
          if (N.Kind == ExprKind::Call)
            Found = &N;
          N.forEachChildExpr([&](const ExprPtr &C) { Walk(*C); });
        };
        if (E)
          Walk(*E);
      });
    });
    EXPECT_NE(Found, nullptr);
    return Found ? std::vector<ExprPtr>(Found->Operands.begin(),
                                        Found->Operands.end())
                 : std::vector<ExprPtr>{};
  };
  const auto Direct = Arguments(NdOp::CALL);
  ASSERT_GE(Direct.size(), 4u);
  for (size_t K = 1; K < 4; ++K) {
    ASSERT_EQ(Direct[K]->Kind, ExprKind::Const) << K;
    EXPECT_EQ(Direct[K]->ConstVal, 0u) << K;
  }
  const auto Dispatched = Arguments(NdOp::INDIR_CALL);
  ASSERT_GE(Dispatched.size(), 2u);
  EXPECT_FALSE(Dispatched[1]->Kind == ExprKind::Const &&
               Dispatched[1]->ConstVal == 0);
}

TEST(HighControlFlowSemantics, RenameCleanupKeepsLabelsOfRemovedStatements) {
  // v = 7; if (c) goto X; v = 3; X: v = v; return v; -- the self copy goes,
  // but the jump still needs its label.
  auto Self = assign(0x1010, 1, 0);
  Self.Val = local(1);
  HighFunc F;
  F.Body = {assign(0x0ffc, 1, 7), conditional(0x1000, 0x1010),
            assign(0x1004, 1, 3), Self, result(0x1014, local(1))};
  postRenameCleanup(F.Body);
  auto Labeled = [&](va_t Addr) {
    bool Found = false;
    walkStmts(F.Body, [&](const HighStmt &S) { Found |= S.Addr == Addr; });
    return Found;
  };
  EXPECT_TRUE(Labeled(0x1010));
  EXPECT_EQ(execute(F, 1, /*RequireExactTargets=*/true),
            std::optional<uint64_t>(7));
  EXPECT_EQ(execute(F, 0, /*RequireExactTargets=*/true),
            std::optional<uint64_t>(3));

  // X: v = 1; v = 2; -- the overwritten assignment goes, its label stays.
  F.Body = {conditional(0x1000, 0x1010), assign(0x1004, 1, 3),
            assign(0x1010, 1, 1), assign(0x1012, 1, 2),
            result(0x1014, local(1))};
  postRenameCleanup(F.Body);
  EXPECT_TRUE(Labeled(0x1010));
  EXPECT_EQ(execute(F, 1, /*RequireExactTargets=*/true),
            std::optional<uint64_t>(2));
}

TEST(HighControlFlowSemantics, ByteWriteIntoUnsetRegisterDropsUnreadBytes) {
  // v = CONCAT(unset upper seven bytes, 1); return (uint8_t)v; -- `mov al,
  // 1` in a function that never set RAX. Only the low byte is read, so the
  // unset bytes are dropped instead of printing as an unknown register.
  auto ByteWrite = [] {
    auto Upper = HighExpr::makeBinop(NdOp::SUBBYTES, HighExpr::makeUndef(8),
                                     HighExpr::makeConst(1, 4));
    Upper->Type = NdType::makeInt(7, false);
    auto Low = HighExpr::makeConst(1, 1);
    auto Joined = HighExpr::makeBinop(NdOp::CONCAT, Upper, Low);
    Joined->Type = NdType::makeInt(8, false);
    auto Write = assign(0x1000, 1, 0);
    Write.Val = Joined;
    return Write;
  };
  auto LowByte =
      HighExpr::makeBinop(NdOp::SUBBYTES, local(1), HighExpr::makeConst(0, 4));
  LowByte->Type = NdType::makeInt(1, false);
  auto HasUndef = [](const HighFunc &F) {
    bool Found = false;
    walkStmts(F.Body, [&](const HighStmt &S) {
      forEachExpr(S, [&](const ExprPtr &E) {
        std::function<void(const HighExpr &)> Walk = [&](const HighExpr &N) {
          Found |= N.Kind == ExprKind::Undef;
          N.forEachChildExpr([&](const ExprPtr &C) { Walk(*C); });
        };
        if (E)
          Walk(*E);
      });
    });
    return Found;
  };
  HighFunc F;
  F.Body = {ByteWrite(), result(0x1004, LowByte)};
  narrowUnreadRegisterBytes(F);
  EXPECT_FALSE(HasUndef(F));
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(1));

  // A full-width read observes the unset bytes, so they stay.
  HighStmt Keep;
  Keep.Kind = StmtKind::Store;
  Keep.Addr = 0x1002;
  Keep.StoreAddr = HighExpr::makeConst(0x9000, 8);
  Keep.StoreVal = local(1);
  F.Body = {ByteWrite(), Keep, result(0x1004, LowByte)};
  narrowUnreadRegisterBytes(F);
  EXPECT_TRUE(HasUndef(F));
}

TEST(HighControlFlowSemantics, ByteReadOfArithmeticDropsUnreadBytes) {
  // v = CONCAT(unset upper bytes, 7); return (uint8_t)(v + 0xFE); -- `and
  // al, 7; lea ecx, [rax-2]; cmp cl, ..`: the low byte of a sum reads only
  // the operands' low bytes, and the low byte of CONCAT(h, l) never reads h.
  auto ByteWrite = [] {
    auto Upper = HighExpr::makeBinop(NdOp::SUBBYTES, HighExpr::makeUndef(8),
                                     HighExpr::makeConst(1, 4));
    Upper->Type = NdType::makeInt(7, false);
    auto Joined =
        HighExpr::makeBinop(NdOp::CONCAT, Upper, HighExpr::makeConst(7, 1));
    Joined->Type = NdType::makeInt(8, false);
    auto Write = assign(0x1000, 1, 0);
    Write.Val = Joined;
    return Write;
  };
  auto LowByteOf = [](ExprPtr Value) {
    auto Low =
        HighExpr::makeBinop(NdOp::SUBBYTES, Value, HighExpr::makeConst(0, 4));
    Low->Type = NdType::makeInt(1, false);
    return Low;
  };
  auto HasUndef = [](const HighFunc &F) {
    bool Found = false;
    walkStmts(F.Body, [&](const HighStmt &S) {
      forEachExpr(S, [&](const ExprPtr &E) {
        std::function<void(const HighExpr &)> Walk = [&](const HighExpr &N) {
          Found |= N.Kind == ExprKind::Undef;
          N.forEachChildExpr([&](const ExprPtr &C) { Walk(*C); });
        };
        if (E)
          Walk(*E);
      });
    });
    return Found;
  };
  auto Sum = HighExpr::makeBinop(NdOp::INT_ADD, local(1),
                                 HighExpr::makeConst(0xFE, 8));
  Sum->Type = NdType::makeInt(8, false);
  HighFunc F;
  F.Body = {ByteWrite(), result(0x1004, LowByteOf(Sum))};
  narrowUnreadRegisterBytes(F);
  EXPECT_FALSE(HasUndef(F));
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(5));

  // The upper bytes of v reach the result only through a high part that
  // the low byte never reads.
  auto High =
      HighExpr::makeBinop(NdOp::SUBBYTES, local(1), HighExpr::makeConst(1, 4));
  High->Type = NdType::makeInt(7, false);
  auto Rejoined = HighExpr::makeBinop(NdOp::CONCAT, High, LowByteOf(local(1)));
  Rejoined->Type = NdType::makeInt(8, false);
  auto Plus =
      HighExpr::makeBinop(NdOp::INT_ADD, Rejoined, HighExpr::makeConst(74, 8));
  Plus->Type = NdType::makeInt(8, false);
  F.Body = {ByteWrite(), result(0x1004, LowByteOf(Plus))};
  narrowUnreadRegisterBytes(F);
  EXPECT_FALSE(HasUndef(F));
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(81));

  // So are the upper bytes of a register the function never sets: they
  // would print as an unknown register.
  MedVar Unset;
  Unset.Kind = MedVar::Reg;
  Unset.Id = 9;
  Unset.Size = 8;
  auto UnsetUpper = HighExpr::makeBinop(
      NdOp::SUBBYTES, HighExpr::makeVar(Unset), HighExpr::makeConst(1, 4));
  UnsetUpper->Type = NdType::makeInt(7, false);
  auto FromUnset =
      HighExpr::makeBinop(NdOp::CONCAT, UnsetUpper, HighExpr::makeConst(7, 1));
  FromUnset->Type = NdType::makeInt(8, false);
  auto UnsetWrite = assign(0x1000, 1, 0);
  UnsetWrite.Val = FromUnset;
  F.Body = {UnsetWrite, result(0x1004, LowByteOf(Sum))};
  narrowUnreadRegisterBytes(F);
  bool ReadsUnset = false;
  walkStmts(F.Body, [&](const HighStmt &S) {
    forEachExpr(S, [&](const ExprPtr &E) {
      std::function<void(const HighExpr &)> Walk = [&](const HighExpr &N) {
        ReadsUnset |= N.Kind == ExprKind::Var && N.Var.Kind == MedVar::Reg;
        N.forEachChildExpr([&](const ExprPtr &C) { Walk(*C); });
      };
      if (E)
        Walk(*E);
    });
  });
  EXPECT_FALSE(ReadsUnset);
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(5));

  // The low byte of a right shift reads the bytes above it.
  auto Shifted =
      HighExpr::makeBinop(NdOp::INT_RIGHT, local(1), HighExpr::makeConst(8, 8));
  Shifted->Type = NdType::makeInt(8, false);
  F.Body = {ByteWrite(), result(0x1004, LowByteOf(Shifted))};
  narrowUnreadRegisterBytes(F);
  EXPECT_TRUE(HasUndef(F));
}

TEST(HighControlFlowSemantics, ReadUsedByTheNextStatementMovesIntoIt) {
  // t = *p; S;  -- S reads *p in t's place when S reads all its operands
  // before any effect of its own.
  auto Load = [] {
    auto L = std::make_shared<HighExpr>();
    L->Kind = ExprKind::Load;
    L->Type = NdType::makeInt(8);
    L->Operands = {local(9)};
    return L;
  };
  auto Read = [&] {
    HighStmt S = assign(0x1000, 2, 0);
    S.Val = Load();
    return S;
  };
  auto Call = [](std::vector<ExprPtr> Args) {
    auto C = std::make_shared<HighExpr>();
    C->Kind = ExprKind::Call;
    C->Type = NdType::makeInt(8);
    C->CallAddr = 0x5000;
    C->Operands = std::move(Args);
    return C;
  };
  auto TakesLoad = [](const ExprPtr &E) {
    bool Found = false;
    std::function<void(const HighExpr &)> Walk = [&](const HighExpr &N) {
      Found |= N.Kind == ExprKind::Load;
      N.forEachChildExpr([&](const ExprPtr &C) { Walk(*C); });
    };
    if (E)
      Walk(*E);
    return Found;
  };
  // A store of the value: `*q = *p;`.
  HighStmt Store;
  Store.Kind = StmtKind::Store;
  Store.Addr = 0x1004;
  Store.StoreAddr = local(8);
  Store.StoreVal = local(2);
  HighFunc F;
  F.Body = {Read(), Store, result(0x1008, HighExpr::makeConst(0, 8))};
  EXPECT_TRUE(inlineAdjacentLoads(F));
  ASSERT_EQ(F.Body.size(), 2U);
  EXPECT_TRUE(TakesLoad(F.Body[0].StoreVal));

  // A direct argument of a call whose arguments are pure.
  HighStmt Use = assign(0x1004, 3, 0);
  Use.Val = Call({local(2), HighExpr::makeConst(1, 8)});
  F.Body = {Read(), Use, result(0x1008, local(3))};
  EXPECT_TRUE(inlineAdjacentLoads(F));
  ASSERT_EQ(F.Body.size(), 2U);
  EXPECT_TRUE(TakesLoad(F.Body[0].Val));

  // Beside another call, which may write *p first, the read stays.
  HighStmt Beside = assign(0x1004, 3, 0);
  Beside.Val = HighExpr::makeBinop(NdOp::INT_ADD, Call({}), local(2));
  Beside.Val->Type = NdType::makeInt(8);
  F.Body = {Read(), Beside, result(0x1008, local(3))};
  EXPECT_FALSE(inlineAdjacentLoads(F));

  // A loop condition runs again; the read ran once.
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Addr = 0x1004;
  Loop.Cond = local(2);
  F.Body = {Read(), Loop, result(0x1008, HighExpr::makeConst(0, 8))};
  EXPECT_FALSE(inlineAdjacentLoads(F));
}

TEST(HighControlFlowSemantics, CopyBackJoinsItsDefinition) {
  // t = x + 1; y = 5; x = t; return x + y;  -- x takes x + 1 at once.
  auto Plus = [](int Id, uint64_t Value) {
    auto Sum = HighExpr::makeBinop(NdOp::INT_ADD, local(Id),
                                   HighExpr::makeConst(Value, 8));
    Sum->Type = NdType::makeInt(8);
    return Sum;
  };
  auto Program = [&](HighStmt Between) {
    HighStmt Def = assign(0x1004, 2, 0);
    Def.Val = Plus(1, 1);
    HighStmt Copy = assign(0x100c, 1, 0);
    Copy.Val = local(2);
    HighFunc F;
    F.Body = {
        assign(0x1000, 1, 41), Def, Between, Copy,
        result(0x1010, HighExpr::makeBinop(NdOp::INT_ADD, local(1), local(3)))};
    F.Body.back().RetVal->Type = NdType::makeInt(8);
    return F;
  };
  HighFunc F = Program(assign(0x1008, 3, 5));
  const auto Expected = execute(F, 0);
  EXPECT_TRUE(foldCopiesIntoDefinitions(F));
  EXPECT_EQ(F.Body.size(), 4U);
  EXPECT_EQ(execute(F, 0), Expected);
  EXPECT_EQ(Expected, std::optional<uint64_t>(47));

  // A statement between that reads x keeps the temporary.
  HighStmt ReadsX = assign(0x1008, 3, 0);
  ReadsX.Val = local(1);
  HighFunc Reads = Program(ReadsX);
  EXPECT_FALSE(foldCopiesIntoDefinitions(Reads));

  // So does a label between, which a jump may enter past the definition.
  HighFunc Entered = Program(assign(0x1008, 3, 5));
  HighStmt Jump;
  Jump.Kind = StmtKind::Goto;
  Jump.GotoTarget = 0x1008;
  Entered.Body.push_back(Jump);
  EXPECT_FALSE(foldCopiesIntoDefinitions(Entered));
}

TEST(HighControlFlowSemantics, ExceptHandlerJumpToAReturnTailBecomesItsCopy) {
  // __try { v = 1; } __except (...) { v = 2; goto R; } v = 3; R: return v;
  // The handler's jump reaches a return tail, which it now returns through.
  HighStmt Try;
  Try.Kind = StmtKind::SEHTry;
  Try.Addr = 0x1000;
  Try.Body = {assign(0x1000, 1, 1)};
  HighEHClause Except;
  Except.Kind = HighEHClauseKind::SEHExcept;
  Except.HandlerVA = 0x1040;
  Try.EHClauses = {Except};
  Try.EHClauseBodies = {{assign(0x1040, 1, 2), jump(0x1044, 0x1020)}};
  HighFunc F;
  F.Body = {Try, assign(0x1010, 1, 3), result(0x1020, local(1))};
  EXPECT_TRUE(duplicateSmallReturnTails(F.Body));
  ASSERT_EQ(F.Body.front().EHClauseBodies.size(), 1u);
  const auto &Handler = F.Body.front().EHClauseBodies.front();
  ASSERT_FALSE(Handler.empty());
  EXPECT_EQ(Handler.back().Kind, StmtKind::Return);
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
}

TEST(HighControlFlowSemantics, MergedTestsKeepTheFirstTestsLabel) {
  // v = 7; if (c & 8) { if (c & 16) { v = 5; goto X; } v = 6; }
  // X: if (c & 2) goto L; if (c & 4) { L: v = v + 100; } return v;
  // Merging the two tests into `if (c & 2 || c & 4)` erased the first one,
  // which the inner jump enters: X labelled no statement, as in
  // runtime.(*unwinder).resolveInternal, whose C would not compile.  The
  // merged test evaluates the first one first and takes its label.
  const auto Bit = [](uint64_t Mask) {
    return HighExpr::makeBinop(NdOp::INT_AND, local(0),
                               HighExpr::makeConst(Mask, 8));
  };
  HighStmt Inner;
  Inner.Kind = StmtKind::If;
  Inner.Addr = 0x1006;
  Inner.Cond = Bit(16);
  Inner.Body = {assign(0x1007, 1, 5), jump(0x1008, 0x1010)};
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Addr = 0x1004;
  Outer.Cond = Bit(8);
  Outer.Body = {Inner, assign(0x100A, 1, 6)};
  HighStmt First = conditional(0x1010, 0x1030);
  First.Cond = Bit(2);
  auto Add = assign(0x1030, 1, 0);
  Add.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(100, 8));
  HighStmt Second;
  Second.Kind = StmtKind::If;
  Second.Addr = 0x1020;
  Second.Cond = Bit(4);
  Second.Body = {Add};
  HighFunc F;
  F.Body = {assign(0x1000, 1, 7), Outer, First, Second,
            result(0x1040, local(1))};
  reduceSingleUseGotos(F.Body, /*SpliceRegions=*/false);
  for (uint64_t C = 0; C < 32; ++C) {
    const uint64_t Start = !(C & 8) ? 7 : (C & 16) ? 5 : 6;
    const uint64_t Expected = Start + ((C & 6) ? 100 : 0);
    EXPECT_EQ(execute(F, C, /*RequireExactTargets=*/true),
              std::optional<uint64_t>(Expected))
        << C;
  }
}

TEST(HighControlFlowSemantics, AJumpToWhatFollowsItsTryTakesNoCopy) {
  // __try { v = 1; } __except (...) { v = 2; goto T; } T: v = v + 3;
  // return v; -- falling off the handler reaches T too, so the jump is the
  // fall-through a later pass drops.  A copy of the tail in the handler
  // printed the code after the try twice.  So in an arm of an if.
  const auto Add = [] {
    auto S = assign(0x1010, 1, 0);
    S.Val =
        HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(3, 8));
    return S;
  };
  HighStmt Try;
  Try.Kind = StmtKind::SEHTry;
  Try.Addr = 0x1000;
  Try.Body = {assign(0x1000, 1, 1)};
  HighEHClause Except;
  Except.Kind = HighEHClauseKind::SEHExcept;
  Except.HandlerVA = 0x1040;
  Try.EHClauses = {Except};
  Try.EHClauseBodies = {{assign(0x1040, 1, 2), jump(0x1044, 0x1010)}};
  HighFunc F;
  F.Body = {Try, Add(), result(0x1020, local(1))};
  EXPECT_FALSE(duplicateSmallReturnTails(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::Return), 1u);

  HighStmt Arm;
  Arm.Kind = StmtKind::If;
  Arm.Addr = 0x1004;
  Arm.Cond = local(0);
  Arm.Body = {assign(0x1008, 1, 2), jump(0x100C, 0x1010)};
  HighFunc G;
  G.Body = {assign(0x1000, 1, 1), Arm, Add(), result(0x1020, local(1))};
  const uint64_t Inputs[] = {0, 1};
  const uint64_t Results[] = {4, 5};
  for (size_t I = 0; I < 2; ++I)
    ASSERT_EQ(execute(G, Inputs[I]), Results[I]) << Inputs[I];
  EXPECT_FALSE(duplicateSmallReturnTails(G.Body));
  EXPECT_EQ(countKind(G, StmtKind::Return), 1u);
  for (size_t I = 0; I < 2; ++I)
    EXPECT_EQ(execute(G, Inputs[I]), Results[I]) << Inputs[I];
}

TEST(HighControlFlowSemantics, CodeAfterALoopInAnArmMovesToItsOnlyBreak) {
  // v = c; if (c) { while (1) { ... goto out; ... break; } v = v + 100; }
  // out: return v; -- the jump's target is what follows the arm, which the
  // arm reaches by falling off its end after the addition.
  HighFunc F = loopWithExitJump(false);
  auto Follow = assign(0x1020, 1, 0);
  Follow.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(100, 8));
  HighStmt Arm;
  Arm.Kind = StmtKind::If;
  Arm.Addr = 0x1008;
  Arm.Cond = local(0);
  Arm.Body = {F.Body[1], Follow};
  F.Body = {F.Body[0], Arm, F.Body[2]};
  const uint64_t Inputs[] = {0, 3, 4, 8};
  const uint64_t Results[] = {0, 102, 3, 7};
  for (size_t I = 0; I < 4; ++I)
    ASSERT_EQ(execute(F, Inputs[I]), Results[I]) << Inputs[I];
  EXPECT_TRUE(breakToTheLoopFollow(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  for (size_t I = 0; I < 4; ++I)
    EXPECT_EQ(execute(F, Inputs[I]), Results[I]) << Inputs[I];
}

TEST(HighControlFlowSemantics,
     JoinedLoadsKeepEveryOverlappingRegistrationWrite) {
  // ESI is defined both at installation and on a handler entry. HighIR
  // no longer has a single address for its reload after the join.
  MedVar SP;
  SP.Kind = MedVar::Reg;
  SP.TheArch = Arch::X86;
  SP.RegOff = x86reg::RSP;
  SP.Size = 4;
  MedVar Base = SP;
  Base.RegOff = x86reg::RSI;
  Base.SSAVer = 3;
  for (int32_t Byte : {-1, 0, 1, 3, 4}) {
    SCOPED_TRACE(Byte);
    HighFunc F;
    F.FrameSize = 72;
    HighStmt Write;
    Write.Kind = StmtKind::Store;
    Write.Addr = 0x1000;
    Write.StoreAddr = HighExpr::makeBinop(NdOp::INT_SUB, HighExpr::makeVar(SP),
                                          HighExpr::makeConst(72, 4));
    Write.StoreVal = HighExpr::makeConst(0x12345678, 4);
    HighStmt Load = assign(0x1010, 1, 0);
    Load.Val = HighExpr::makeLoad(HighExpr::makeVar(Base), NdType::makeInt(1));
    F.Body = {Write, Load};
    RegistrationDisplayFacts Facts;
    Facts.FrameFromEntry = -4;
    Facts.StackFromEntry = -72;
    Facts.FrameReads[-68 + Byte] = {Load.Addr};
    dropUnreadRegistrationStackWrites(F, Facts, Arch::X86);
    ASSERT_FALSE(F.Body.empty());
    EXPECT_EQ(F.Body.front().Kind == StmtKind::Store, Byte >= 0 && Byte < 4);
    EXPECT_EQ(F.Body.back().Addr, Load.Addr);
  }
}

TEST(HighControlFlowSemantics, FinallyArgumentsOnlyReplaceFullyCoveredSaves) {
  enum Case { Covered, Early, Partial, OtherPath, Interrupted, Joined };
  for (Case Kind : {Covered, Early, Partial, OtherPath, Interrupted, Joined}) {
    SCOPED_TRACE(Kind);
    RegistrationDisplayFacts Facts;
    Facts.FrameFromEntry = -4;
    Facts.StackFromEntry = -20;
    HighFunc F;
    F.FrameSize = 40;
    MedVar SP;
    SP.Kind = MedVar::Reg;
    SP.TheArch = Arch::X86;
    SP.RegOff = x86reg::RSP;
    SP.Size = 4;
    MedVar Saved = SP;
    Saved.RegOff = x86reg::RBX;
    const auto Word = HighExpr::makeBinop(NdOp::INT_SUB, HighExpr::makeVar(SP),
                                          HighExpr::makeConst(32, 4));
    HighStmt Save;
    Save.Kind = StmtKind::Store;
    Save.Addr = 0x1000;
    Save.StoreAddr = Word;
    Save.StoreVal = HighExpr::makeVar(Saved, NdType::makeInt(4));
    HighStmt Argument = Save;
    Argument.Addr = 0x1020;
    Argument.StoreVal = HighExpr::makeConst(0, Kind == Partial ? 2 : 4);
    HighStmt Load = assign(0x1030, 1, 0);
    Load.Val = HighExpr::makeLoad(Word, NdType::makeInt(4));
    HighStmt Try;
    Try.Kind = StmtKind::SEHTry;
    Try.EHClauses.resize(1);
    Try.EHClauses.front().Kind = HighEHClauseKind::SEHFinally;
    Try.EHClauseBodies = {{Argument, Load}};
    auto &Body = Try.EHClauseBodies.front();
    if (Kind == Early)
      std::swap(Body.front(), Body.back());
    if (Kind == OtherPath)
      Try.Body.push_back(Load);
    if (Kind == Joined) {
      HighStmt Other = assign(0x1010, 2, 0);
      Other.Val = HighExpr::makeLoad(local(4), NdType::makeInt(1));
      Try.Body.push_back(Other);
      Facts.FrameReads[-25] = {Other.Addr};
    }
    if (Kind == Interrupted) {
      HighStmt Call;
      Call.Kind = StmtKind::Call;
      Call.CallExpr = HighExpr::makeCall("observe", 0x2000, {});
      Body.insert(Body.begin() + 1, Call);
    }
    F.Body = {Save, Try};
    dropUnreadRegistrationStackWrites(F, Facts, Arch::X86);
    ASSERT_FALSE(F.Body.empty());
    EXPECT_EQ(F.Body.front().Kind == StmtKind::SEHTry, Kind == Covered);
    EXPECT_EQ(F.Body.back().EHClauseBodies.front().size(), Body.size());
  }
}

TEST(HighControlFlowSemantics, BackwardJumpsAroundATryBecomeALoop) {
  // X: __try { v = v - 1; if (v & 1) goto X; } __except (...) { v = 9; }
  // if (v) goto X; return v; -- the jump out of the try body back to X is
  // the loop's continue, exactly as the jump after the try is.
  auto Step = assign(0x1004, 1, 0);
  Step.Val =
      HighExpr::makeBinop(NdOp::INT_SUB, local(1), HighExpr::makeConst(1, 8));
  HighStmt Odd;
  Odd.Kind = StmtKind::If;
  Odd.Addr = 0x1008;
  Odd.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(1), HighExpr::makeConst(1, 8));
  Odd.Body = {jump(0x1008, 0x1000)};
  HighStmt Try;
  Try.Kind = StmtKind::SEHTry;
  Try.Addr = 0x1000;
  Try.Body = {Step, Odd};
  HighEHClause Except;
  Except.Kind = HighEHClauseKind::SEHExcept;
  Except.HandlerVA = 0x1040;
  Try.EHClauses = {Except};
  Try.EHClauseBodies = {{assign(0x1040, 1, 9)}};
  HighStmt Again;
  Again.Kind = StmtKind::If;
  Again.Addr = 0x1010;
  Again.Cond = local(1);
  Again.Body = {jump(0x1010, 0x1000)};
  HighFunc F;
  F.Body = {Try, Again, result(0x1014, local(1))};
  EXPECT_TRUE(loopifyBackwardGotos(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  ASSERT_EQ(F.Body.front().Kind, StmtKind::While);
  ASSERT_FALSE(F.Body.front().Body.empty());
  EXPECT_EQ(F.Body.front().Body.front().Kind, StmtKind::SEHTry);

  // A jump back to X out of a __finally body is not a `continue`: leaving a
  // termination handler that way is not the same transfer.
  Try.EHClauses.front().Kind = HighEHClauseKind::SEHFinally;
  Try.Body = {Step};
  Try.EHClauseBodies = {{Odd}};
  HighFunc G;
  G.Body = {Try, Again, result(0x1014, local(1))};
  EXPECT_FALSE(loopifyBackwardGotos(G.Body));
  EXPECT_EQ(countKind(G, StmtKind::Goto), 2u);
}

namespace {
/// A MedIR function from (start address, operations, successors) blocks; the
/// predecessors follow from the successors.
MedFunc treeFunction(
    const std::vector<std::tuple<va_t, std::vector<MedOp>, std::vector<int>>>
        &Blocks) {
  MedFunc M;
  M.Entry = std::get<0>(Blocks.front());
  M.Name = "dispatch_tree";
  M.ReturnType = NdType::makeInt(8, false);
  M.Blocks.resize(Blocks.size());
  for (size_t I = 0; I < Blocks.size(); ++I) {
    MedBlock &B = M.Blocks[I];
    B.Id = static_cast<int>(I);
    B.StartAddr = std::get<0>(Blocks[I]);
    B.EndAddr = B.StartAddr + 0x10;
    B.Ops = std::get<1>(Blocks[I]);
    B.Succs = std::get<2>(Blocks[I]);
  }
  for (const MedBlock &B : M.Blocks)
    for (int Succ : B.Succs)
      M.Blocks[Succ].Preds.push_back(B.Id);
  return M;
}

/// Case values of the switches in \p F.
std::set<uint64_t> switchCaseValues(const HighFunc &F) {
  std::set<uint64_t> Values;
  walkStmts(F.Body, [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Switch)
      for (const SwitchCase &C : S.Cases)
        Values.insert(C.Value);
  });
  return Values;
}

/// Parts of a compare-tree test over one 64-bit parameter on x64.
struct TreeParts {
  const Arch Architecture = Arch::X64;
  MedVar Input;
  int Next = 1;
  TreeParts() {
    Input = machineValue(0, Architecture);
    Input.Kind = MedVar::Param;
    Input.RegOff = getTargetRegInfo(Architecture).IntParamRegs[0];
  }
  static MedVar constant(uint64_t V) { return MedVar::makeConst(V, 8); }
  MedVar value() { return machineValue(Next++, Architecture); }
  MedVar flag() {
    MedVar V = value();
    V.Size = 1;
    return V;
  }
  MedVar returnRegister() {
    MedVar R = value();
    R.Kind = MedVar::Reg;
    R.RegOff = getTargetRegInfo(Architecture).IntReturnReg;
    R.SSAVer = Next;
    return R;
  }
  /// `return V` at \p At.
  std::vector<MedOp> leaf(va_t At, uint64_t V) {
    const MedVar R = returnRegister();
    return {operation(NdOp::COPY, At, R, {constant(V)}),
            operation(NdOp::RETURN, At + 4, {}, {R})};
  }
  std::vector<MedOp> branch(va_t At, NdOp Compare, MedVar Left, MedVar Right,
                            va_t Target) {
    const MedVar F = flag();
    return {operation(Compare, At, F, {Left, Right}),
            operation(NdOp::COND_BR, At + 4, {}, {constant(Target), F})};
  }
};
} // namespace

TEST(HighControlFlowSemantics, CompareChainLowersToOneSwitch) {
  // sub x, 1; je A; sub x, 1; je B; cmp x, 2; jne D; C: -- the sparse switch
  // `case 1: case 2: case 4: default:` as compilers emit it.
  TreeParts P;
  const MedVar X1 = P.value(), X2 = P.value();
  auto First = P.branch(0x1004, NdOp::INT_EQUAL, X1, P.constant(0), 0x1100);
  First.insert(First.begin(),
               operation(NdOp::INT_SUB, 0x1000, X1, {P.Input, P.constant(1)}));
  auto Second = P.branch(0x1014, NdOp::INT_EQUAL, X2, P.constant(0), 0x1200);
  Second.insert(Second.begin(),
                operation(NdOp::INT_SUB, 0x1010, X2, {X1, P.constant(1)}));
  MedFunc M = treeFunction(
      {{0x1000, First, {1, 4}},
       {0x1010, Second, {2, 5}},
       {0x1020,
        P.branch(0x1020, NdOp::INT_NOTEQUAL, X2, P.constant(2), 0x1400),
        {3, 6}},
       {0x1030, P.leaf(0x1030, 40), {}},
       {0x1100, P.leaf(0x1100, 10), {}},
       {0x1200, P.leaf(0x1200, 20), {}},
       {0x1400, P.leaf(0x1400, 7), {}}});
  M.Params = {P.Input};
  MedToHighConverter Converter;
  const HighFunc High = Converter.convert(M, P.Architecture);
  EXPECT_EQ(countKind(High, StmtKind::Switch), 1u);
  EXPECT_EQ(switchCaseValues(High), (std::set<uint64_t>{1, 2, 4}));
  for (uint64_t X : {0ull, 1ull, 2ull, 3ull, 4ull, 5ull, ~0ull}) {
    SCOPED_TRACE(X);
    EXPECT_EQ(execute(High, X), X == 1   ? 10u
                                : X == 2 ? 20u
                                : X == 4 ? 40u
                                         : 7u);
  }
}

TEST(HighControlFlowSemantics, SignedBinarySearchLowersToOneSwitch) {
  // if (x > 5) { if (x == 9) C; } else { if (x == 5) B; if (x == 2) A; } D:
  // a signed spine; every value outside {2, 5, 9} reaches D, -1 included.
  TreeParts P;
  MedFunc M = treeFunction(
      {{0x1000,
        P.branch(0x1000, NdOp::INT_SLESS, P.constant(5), P.Input, 0x1030),
        {1, 3}},
       {0x1010,
        P.branch(0x1010, NdOp::INT_EQUAL, P.Input, P.constant(5), 0x1100),
        {2, 4}},
       {0x1020,
        P.branch(0x1020, NdOp::INT_EQUAL, P.Input, P.constant(2), 0x1200),
        {7, 5}},
       {0x1030,
        P.branch(0x1030, NdOp::INT_EQUAL, P.Input, P.constant(9), 0x1300),
        {7, 6}},
       {0x1100, P.leaf(0x1100, 2), {}},
       {0x1200, P.leaf(0x1200, 1), {}},
       {0x1300, P.leaf(0x1300, 3), {}},
       {0x1400, P.leaf(0x1400, 0), {}}});
  M.Params = {P.Input};
  MedToHighConverter Converter;
  const HighFunc High = Converter.convert(M, P.Architecture);
  EXPECT_EQ(countKind(High, StmtKind::Switch), 1u);
  EXPECT_EQ(switchCaseValues(High), (std::set<uint64_t>{2, 5, 9}));
  for (uint64_t X :
       {0ull, 2ull, 4ull, 5ull, 6ull, 9ull, 10ull, ~0ull, 1ull << 63}) {
    SCOPED_TRACE(X);
    EXPECT_EQ(execute(High, X), X == 2 ? 1u : X == 5 ? 2u : X == 9 ? 3u : 0u);
  }
}

TEST(HighControlFlowSemantics, CompareTreeEdgesWithDifferentValuesStayApart) {
  // The two edges into D give its PHI different values, so D cannot be one
  // default; no tree is left with three case targets, and nothing changes.
  TreeParts P;
  const MedVar Joined = P.returnRegister();
  MedFunc M = treeFunction(
      {{0x1000,
        P.branch(0x1000, NdOp::INT_SLESS, P.constant(5), P.Input, 0x1030),
        {1, 3}},
       {0x1010,
        P.branch(0x1010, NdOp::INT_EQUAL, P.Input, P.constant(5), 0x1100),
        {2, 4}},
       {0x1020,
        P.branch(0x1020, NdOp::INT_EQUAL, P.Input, P.constant(2), 0x1200),
        {7, 5}},
       {0x1030,
        P.branch(0x1030, NdOp::INT_EQUAL, P.Input, P.constant(9), 0x1300),
        {7, 6}},
       {0x1100, P.leaf(0x1100, 2), {}},
       {0x1200, P.leaf(0x1200, 1), {}},
       {0x1300, P.leaf(0x1300, 3), {}},
       {0x1400, {operation(NdOp::RETURN, 0x1400, {}, {Joined})}, {}}});
  M.Blocks[7].Phis = {{Joined, {{2, P.constant(100)}, {3, P.constant(200)}}}};
  M.Params = {P.Input};
  MedToHighConverter Converter;
  const HighFunc High = Converter.convert(M, P.Architecture);
  EXPECT_EQ(countKind(High, StmtKind::Switch), 0u);
  for (uint64_t X : {0ull, 2ull, 5ull, 6ull, 9ull, ~0ull}) {
    SCOPED_TRACE(X);
    EXPECT_EQ(execute(High, X), X == 2   ? 1u
                                : X == 5 ? 2u
                                : X == 9 ? 3u
                                : X == 6 ? 200u
                                         : 100u);
  }
}

TEST(HighControlFlowSemantics, CodeAfterASwitchMovesToItsOnlyFallOut) {
  // switch (x) { case 1: case 2: case 3: v = 10x; goto J; } v = 7; goto K;
  // J: return v; K: return 99; -- only the missing default falls out of the
  // switch, so `v = 7; goto K;` becomes the default and every goto J breaks.
  for (bool SecondFallOut : {false, true}) {
    SCOPED_TRACE(SecondFallOut);
    HighStmt Dispatch;
    Dispatch.Kind = StmtKind::Switch;
    Dispatch.Addr = 0x1000;
    Dispatch.SwitchExpr = local(0);
    for (uint64_t V : {1, 2, 3})
      Dispatch.Cases.push_back(
          {V,
           {assign(0x1000 + V * 4, 1, V * 10), jump(0x1000 + V * 4, 0x1100)}});
    // A case that falls out too keeps the code where it is.
    if (SecondFallOut)
      Dispatch.Cases.back().Body.pop_back();
    HighFunc F;
    F.Body = {Dispatch, assign(0x1040, 1, 7), jump(0x1044, 0x1200),
              result(0x1100, local(1)),
              result(0x1200, HighExpr::makeConst(99, 8))};
    auto Expected = [&](uint64_t X) -> uint64_t {
      if (X == 3 && SecondFallOut)
        return 99;
      return X >= 1 && X <= 3 ? X * 10 : 99;
    };
    for (uint64_t X : {0, 1, 2, 3, 4})
      ASSERT_EQ(execute(F, X), std::optional<uint64_t>(Expected(X)));
    const size_t Gotos = countKind(F, StmtKind::Goto);
    breakToTheLoopFollow(F.Body);
    EXPECT_EQ(countKind(F, StmtKind::Goto), SecondFallOut ? Gotos : 1u);
    for (uint64_t X : {0, 1, 2, 3, 4})
      EXPECT_EQ(execute(F, X), std::optional<uint64_t>(Expected(X)));
  }
}

TEST(HighControlFlowSemantics, AnAddressIsNoCaseOfARecoveredSwitch) {
  // `if (x == &a) ... if (x == &b) ...`: C gives the objects places of their
  // own, which no case label can name.
  for (const auto Provenance :
       {ConstantAddressProvenance::Unknown, ConstantAddressProvenance::Scalar,
        ConstantAddressProvenance::Address,
        ConstantAddressProvenance::DataAddress,
        ConstantAddressProvenance::CodeAddress})
    for (const bool Difference : {false, true}) {
      SCOPED_TRACE(static_cast<int>(Provenance));
      SCOPED_TRACE(Difference);
      HighFunc F;
      for (unsigned Case = 0; Case < 3; ++Case) {
        auto Branch = conditional(0x1000 + 4 * Case, 0x1100 + 0x100 * Case);
        ExprPtr Object = HighExpr::makeConst(0x2000 + 8 * Case, 8, Provenance);
        Branch.Cond = Difference
                          ? HighExpr::makeBinop(
                                NdOp::INT_EQUAL,
                                HighExpr::makeBinop(NdOp::INT_SUB, local(0),
                                                    std::move(Object)),
                                HighExpr::makeConst(0, 8))
                          : HighExpr::makeBinop(NdOp::INT_EQUAL, local(0),
                                                std::move(Object));
        F.Body.push_back(std::move(Branch));
      }
      F.Body.push_back(result(0x1010, HighExpr::makeConst(99, 8)));
      for (unsigned Case = 0; Case < 3; ++Case)
        F.Body.push_back(
            result(0x1100 + 0x100 * Case, HighExpr::makeConst(Case + 10, 8)));
      recoverSwitchStatements(F, {});
      EXPECT_EQ(countKind(F, StmtKind::Switch),
                isAddressProvenance(Provenance) ? 0u : 1u);
      for (const uint64_t Input : {0x1FF8, 0x2000, 0x2008, 0x2010, 0x2018}) {
        SCOPED_TRACE(Input);
        EXPECT_EQ(execute(F, Input), Input >= 0x2000 && Input <= 0x2010
                                         ? (Input - 0x2000) / 8 + 10
                                         : 99);
      }
    }
}

TEST(HighControlFlowSemantics, AnAddressIsNoCaseOfACompareTree) {
  // The same tests against three numbers or three objects, one of which a
  // register holds: only the numbers make a switch.
  for (const bool Objects : {false, true}) {
    SCOPED_TRACE(Objects);
    TreeParts P;
    const auto Tested = [&](uint64_t Value) {
      MedVar V = P.constant(Value);
      if (Objects)
        V.Provenance = ConstantAddressProvenance::DataAddress;
      return V;
    };
    const MedVar Held = P.value();
    auto Root = P.branch(0x1004, NdOp::INT_EQUAL, P.Input, Held, 0x1100);
    Root.insert(Root.begin(),
                operation(NdOp::COPY, 0x1000, Held, {Tested(0x2000)}));
    MedFunc M = treeFunction(
        {{0x1000, Root, {1, 4}},
         {0x1010,
          P.branch(0x1010, NdOp::INT_EQUAL, P.Input, Tested(0x2008), 0x1200),
          {2, 5}},
         {0x1020,
          P.branch(0x1020, NdOp::INT_EQUAL, P.Input, Tested(0x2010), 0x1300),
          {3, 6}},
         {0x1030, P.leaf(0x1030, 99), {}},
         {0x1100, P.leaf(0x1100, 10), {}},
         {0x1200, P.leaf(0x1200, 11), {}},
         {0x1300, P.leaf(0x1300, 12), {}}});
    M.Params = {P.Input};
    EXPECT_EQ(findCompareTreeSwitches(M).size(), Objects ? 0u : 1u);
    MedToHighConverter Converter;
    const HighFunc High = Converter.convert(M, P.Architecture);
    EXPECT_EQ(countKind(High, StmtKind::Switch), Objects ? 0u : 1u);
    for (const uint64_t X : {0x1FF8, 0x2000, 0x2008, 0x2010, 0x2018}) {
      SCOPED_TRACE(X);
      EXPECT_EQ(execute(High, X),
                std::optional<uint64_t>(
                    X >= 0x2000 && X <= 0x2010 ? (X - 0x2000) / 8 + 10 : 99));
    }
  }
}

TEST(HighControlFlowSemantics, CompareTreeCasesOwningTheirCodeBreakToTheJoin) {
  // switch (x) { case 1: v = 10; case 2: v = 20; case 3: v = 30; default:
  // v = 0; } return v; -- each case block jumps to the join, so the cases
  // end in break.  When the default path may also enter case 2's block, that
  // block is not the case's own and the tree stays branches.
  for (bool Shared : {false, true}) {
    SCOPED_TRACE(Shared);
    TreeParts P;
    const MedVar Reload = P.value();
    const MedVar V[4] = {P.returnRegister(), P.returnRegister(),
                         P.returnRegister(), P.returnRegister()};
    const MedVar Joined = P.returnRegister();
    auto Set = [&](va_t At, int K, uint64_t Value) {
      return std::vector<MedOp>{
          operation(NdOp::COPY, At, V[K], {P.constant(Value)}),
          operation(NdOp::BRANCH, At + 4, {}, {P.constant(0x1400)})};
    };
    auto Root =
        P.branch(0x1004, NdOp::INT_EQUAL, P.Input, P.constant(1), 0x1100);
    Root.insert(Root.begin(), operation(NdOp::STORE, 0x1000, {},
                                        {P.constant(0x9000), P.Input}));
    std::vector<MedOp> Default = Set(0x1030, 0, 0);
    std::vector<int> DefaultSuccs{7};
    if (Shared) {
      // v = 0; if (*p == 7) goto case2; -- a second way into case 2.
      Default =
          P.branch(0x1034, NdOp::INT_EQUAL, Reload, P.constant(7), 0x1200);
      Default.insert(Default.begin(), operation(NdOp::LOAD, 0x1030, Reload,
                                                {P.constant(0x9000)}));
      Default.insert(Default.begin(),
                     operation(NdOp::COPY, 0x1030, V[0], {P.constant(0)}));
      DefaultSuccs = {7, 5};
    }
    MedFunc M = treeFunction(
        {{0x1000, Root, {1, 4}},
         {0x1010,
          P.branch(0x1010, NdOp::INT_EQUAL, P.Input, P.constant(2), 0x1200),
          {2, 5}},
         {0x1020,
          P.branch(0x1020, NdOp::INT_EQUAL, P.Input, P.constant(3), 0x1300),
          {3, 6}},
         {0x1030, Default, DefaultSuccs},
         {0x1100, Set(0x1100, 1, 10), {7}},
         {0x1200, Set(0x1200, 2, 20), {7}},
         {0x1300, Set(0x1300, 3, 30), {7}},
         {0x1400, {operation(NdOp::RETURN, 0x1400, {}, {Joined})}, {}}});
    M.Blocks[7].Phis = {{Joined, {{3, V[0]}, {4, V[1]}, {5, V[2]}, {6, V[3]}}}};
    M.Params = {P.Input};
    EXPECT_EQ(findCompareTreeSwitches(M).size(), Shared ? 0u : 1u);
    MedToHighConverter Converter;
    const HighFunc High = Converter.convert(M, P.Architecture);
    if (!Shared) {
      EXPECT_EQ(countKind(High, StmtKind::Switch), 1u);
      EXPECT_EQ(countKind(High, StmtKind::Goto), 0u);
    }
    for (uint64_t X : {0ull, 1ull, 2ull, 3ull, 4ull, 7ull}) {
      SCOPED_TRACE(X);
      const uint64_t Expected = X >= 1 && X <= 3   ? X * 10
                                : X == 7 && Shared ? 20
                                                   : 0;
      EXPECT_EQ(execute(High, X), Expected);
    }
  }
}

TEST(HighControlFlowSemantics, FrameRegisterReadInACaseKeepsItsDefinition) {
  // rbp = x + 100 before a compare-tree switch whose cases return rbp + k.
  // MSVC uses rbp as an ordinary register: a read inside a case body keeps
  // its definition, which prologue cleanup must not take for a restore.
  TreeParts P;
  MedVar Frame = P.value();
  Frame.Kind = MedVar::Reg;
  Frame.RegOff = getTargetRegInfo(P.Architecture).FramePointer;
  Frame.SSAVer = 1;
  auto Root = P.branch(0x1004, NdOp::INT_EQUAL, P.Input, P.constant(1), 0x1100);
  Root.insert(Root.begin(), operation(NdOp::INT_ADD, 0x1000, Frame,
                                      {P.Input, P.constant(100)}));
  auto Plus = [&](va_t At, uint64_t K) {
    const MedVar R = P.returnRegister();
    return std::vector<MedOp>{
        operation(NdOp::INT_ADD, At, R, {Frame, P.constant(K)}),
        operation(NdOp::RETURN, At + 4, {}, {R})};
  };
  MedFunc M = treeFunction(
      {{0x1000, Root, {1, 4}},
       {0x1010,
        P.branch(0x1010, NdOp::INT_EQUAL, P.Input, P.constant(2), 0x1200),
        {2, 5}},
       {0x1020,
        P.branch(0x1020, NdOp::INT_EQUAL, P.Input, P.constant(3), 0x1300),
        {3, 6}},
       {0x1030, P.leaf(0x1030, 0), {}},
       {0x1100, Plus(0x1100, 1), {}},
       {0x1200, Plus(0x1200, 2), {}},
       {0x1300, Plus(0x1300, 3), {}}});
  M.Params = {P.Input};
  MedToHighConverter Converter;
  const HighFunc High = Converter.convert(M, P.Architecture);
  EXPECT_EQ(countKind(High, StmtKind::Switch), 1u);
  for (uint64_t X : {0ull, 1ull, 2ull, 3ull, 4ull}) {
    SCOPED_TRACE(X);
    EXPECT_NO_THROW(
        EXPECT_EQ(execute(High, X), X >= 1 && X <= 3 ? X + 100 + X : 0u));
  }
}

TEST(HighControlFlowSemantics, LoopEnteredFromOutsideStillBecomesALoop) {
  // v = 10; if (x) goto X; v = 0; X: v = v + 1; if (v < 5) goto X; return v;
  // The jump over `v = 0` lands on X, the first statement of the loop body,
  // which enters the loop as falling into it does; the back edge continues.
  auto Step = assign(0x1010, 1, 0);
  Step.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
  HighStmt Again;
  Again.Kind = StmtKind::If;
  Again.Addr = 0x1014;
  Again.Cond =
      HighExpr::makeBinop(NdOp::INT_LESS, local(1), HighExpr::makeConst(5, 8));
  Again.Body = {jump(0x1014, 0x1010)};
  HighStmt Skip;
  Skip.Kind = StmtKind::If;
  Skip.Addr = 0x1000;
  Skip.Cond = local(0);
  Skip.Body = {jump(0x1000, 0x1010)};
  HighFunc F;
  F.Body = {assign(0x0ffc, 1, 10),   Skip, assign(0x1004, 1, 0), Step, Again,
            result(0x1018, local(1))};
  ASSERT_EQ(execute(F, 0), std::optional<uint64_t>(5));
  ASSERT_EQ(execute(F, 1), std::optional<uint64_t>(11));
  EXPECT_TRUE(loopifyBackwardGotos(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::While), 1u);
  EXPECT_EQ(countKind(F, StmtKind::Goto), 1u);
  // Entered only from outside now, X moves onto the loop statement.
  EXPECT_TRUE(hoistLoopEntryLabels(F.Body));
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(5));
  EXPECT_EQ(execute(F, 1), std::optional<uint64_t>(11));
}

TEST(HighControlFlowSemantics, SmallJumpTailIsCopiedToItsJumps) {
  // if (x == 1) goto Z; if (x == 2) goto Z; v = 5; return v;
  // Z: v = 7; goto Y; Y: return v;  -- nothing falls into Z, so each jump
  // takes a copy of `v = 7; goto Y;` and Z is left unreferenced.
  auto Equals = [](uint64_t K) {
    return HighExpr::makeBinop(NdOp::INT_EQUAL, local(0),
                               HighExpr::makeConst(K, 8));
  };
  HighStmt First = conditional(0x1000, 0x1020);
  First.Cond = Equals(1);
  HighStmt Second = conditional(0x1004, 0x1020);
  Second.Cond = Equals(2);
  HighFunc F;
  F.Body = {First,
            Second,
            assign(0x1008, 1, 5),
            result(0x100c, local(1)),
            assign(0x1020, 1, 7),
            jump(0x1024, 0x1030),
            result(0x1030, local(1))};
  auto Expected = [](uint64_t X) { return X == 1 || X == 2 ? 7u : 5u; };
  for (uint64_t X : {0, 1, 2, 3})
    ASSERT_EQ(execute(F, X), std::optional<uint64_t>(Expected(X)));
  EXPECT_TRUE(duplicateSmallJumpTails(F.Body));
  unsigned ToZ = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    ToZ += S.Kind == StmtKind::Goto && S.GotoTarget == 0x1020;
  });
  EXPECT_EQ(ToZ, 0u);
  for (uint64_t X : {0, 1, 2, 3})
    EXPECT_EQ(execute(F, X), std::optional<uint64_t>(Expected(X)));
}

TEST(HighControlFlowSemantics, MissingNumberedTemporaryFailsOnlyAtTheUse) {
  auto F = enteredLoopFunction("absent_temporary");
  auto Missing = local(19);
  Missing->Var.SSAVer = 3;
  HighStmt Guard;
  Guard.Kind = StmtKind::If;
  Guard.Cond = enteredLoopArgument();
  Guard.Addr = 0x1000;
  Guard.Body = {result(0x1010, Missing)};
  F.Body = {Guard, result(0x1020, HighExpr::makeConst(7, 8))};
  std::string Source;
  llvm::raw_string_ostream OS(Source);
  CEmitterOptions Options;
  Options.TheArch = Arch::X64;
  ASSERT_TRUE(HighCEmitter().emit({F}, OS, Options));
  EXPECT_EQ(Source.find("t19_3"), std::string::npos) << Source;
  EXPECT_NE(
      Source.find("__builtin_trap(); /* no recovered result at 0x1010 */"),
      std::string::npos)
      << Source;
  EXPECT_LT(Source.find("if ("), Source.find("__builtin_trap()")) << Source;
  EXPECT_NE(Source.find("return 7"), std::string::npos) << Source;
}

TEST(HighControlFlowSemantics, CopiedTailKeepsTheFollowingJumpEntry) {
  // Two uses of the tail inside an arm cause copies to jump to its
  // natural follow. That follow is itself a jump to another shared tail
  // and gets rewritten during the same pass.
  HighStmt Arm = conditional(0x1010, 0x1020);
  Arm.Body = {result(0x1014, local(0)), assign(0x1020, 1, 7)};
  HighFunc F;
  F.Body = {conditional(0x1000, 0x1020),
            jump(0x1004, 0x1020),
            Arm,
            jump(0x1024, 0x1030),
            jump(0x1028, 0x1030),
            assign(0x1030, 2, 9),
            jump(0x1034, 0x1040),
            result(0x1040, local(1))};
  ASSERT_TRUE(duplicateSmallJumpTails(F.Body));
  unsigned Jumps = 0, Labels = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    Jumps += S.Kind == StmtKind::Goto && S.GotoTarget == 0x1024;
    Labels += S.Addr == 0x1024;
  });
  EXPECT_EQ(Jumps, 2u);
  EXPECT_EQ(Labels, 1u);
  for (uint64_t X : {0, 1})
    EXPECT_EQ(execute(F, X), std::optional<uint64_t>(7));
}

TEST(HighControlFlowSemantics, CopiedJumpTailsDoNotPublishAnotherEntry) {
  // A and B are both small, shared tails. Copying A leaves a new edge to
  // B, even if B's other users have already received private copies of B.
  HighFunc F;
  auto When = [](va_t PC, unsigned Value, va_t Target) {
    auto S = conditional(PC, Target);
    S.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(0),
                                 HighExpr::makeConst(Value, 8));
    return S;
  };
  F.Body = {When(0x1000, 1, 0x1020), When(0x1004, 2, 0x1020),
            When(0x1008, 3, 0x1040), result(0x100c, HighExpr::makeConst(5, 8)),
            assign(0x1020, 1, 7),    jump(0x1024, 0x1040),
            assign(0x1040, 1, 11),   jump(0x1044, 0x1060),
            result(0x1060, local(1))};
  const auto Before = F;
  ASSERT_TRUE(duplicateSmallJumpTails(F.Body));
  unsigned Owners = 0;
  walkStmts(F.Body, [&](const HighStmt &S) { Owners += S.Addr == 0x1040; });
  EXPECT_EQ(Owners, 1u);
  EXPECT_TRUE(buildHighSourceFlowGraph(F).Diagnostics.Complete);
  for (unsigned X = 0; X <= 4; ++X)
    EXPECT_EQ(execute(F, X, true), execute(Before, X, true));
}

TEST(HighControlFlowSemantics, FiveAssignmentReturnTailIsCopied) {
  // if (x) goto T; v1 = 1; return v1; T: v1..v5 = ...; return v1; -- a tail
  // of limits::kMaxReturnTailStatements pure assignments still takes a copy.
  HighFunc F;
  F.Body = {conditional(0x1000, 0x1010), assign(0x1004, 1, 1),
            result(0x1008, local(1))};
  for (int K = 0; K < static_cast<int>(limits::kMaxReturnTailStatements); ++K)
    F.Body.push_back(assign(0x1010 + 4 * K, 1 + K, 10 + K));
  F.Body.push_back(result(0x1040, local(1)));
  ASSERT_EQ(execute(F, 1), std::optional<uint64_t>(10));
  EXPECT_TRUE(duplicateSmallReturnTails(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  EXPECT_EQ(execute(F, 1), std::optional<uint64_t>(10));
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(1));
}

TEST(HighControlFlowSemantics, BlockEndingAnArmMovesToItsOnlyJump) {
  // if (x) { if (x == 1) v = 1; else goto L; }
  // else { v = 5; return v; L: v = 7; }  return v;
  // L's block, reached only by the jump, runs off the end of the else arm
  // into `return v`: it moves to the jump with a jump to that follow.
  HighStmt Inner;
  Inner.Kind = StmtKind::IfElse;
  Inner.Addr = 0x1004;
  Inner.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(1, 8));
  Inner.Body = {assign(0x1008, 1, 1)};
  Inner.ElseBody = {jump(0x100c, 0x1020)};
  HighStmt Outer;
  Outer.Kind = StmtKind::IfElse;
  Outer.Addr = 0x1000;
  Outer.Cond = local(0);
  Outer.Body = {Inner};
  Outer.ElseBody = {assign(0x1010, 1, 5), result(0x1014, local(1)),
                    assign(0x1020, 1, 7)};
  HighFunc F;
  F.Body = {Outer, result(0x1100, local(1))};
  auto Expected = [](uint64_t X) { return X == 0 ? 5u : X == 1 ? 1u : 7u; };
  // The interpreter resolves only top-level targets, so the jump into the
  // else arm runs only once the block has moved.
  for (uint64_t X : {0, 1})
    ASSERT_EQ(execute(F, X), std::optional<uint64_t>(Expected(X)));
  for (int Round = 0; Round < 4 && reduceSingleUseGotos(F.Body, true); ++Round)
    ;
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  for (uint64_t X : {0, 1, 2})
    EXPECT_EQ(execute(F, X), std::optional<uint64_t>(Expected(X)));
}

TEST(HighControlFlowSemantics, NestedRegionSplicesRetainTheirOuterFollow) {
  // The single-entry tail ends inside an arm. Moving it to the other arm
  // must still reach the return after all enclosing containers. A wrong
  // parent can instead select a sibling/default return or lose the follow.
  for (const auto Kind : {StmtKind::Block, StmtKind::IfElse, StmtKind::Switch})
    for (unsigned Depth : {0u, 9u, 41u}) {
      SCOPED_TRACE(static_cast<int>(Kind));
      SCOPED_TRACE(Depth);
      HighStmt Inner;
      Inner.Kind = StmtKind::IfElse;
      Inner.Addr = 0x1004;
      Inner.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(0),
                                       HighExpr::makeConst(1, 8));
      Inner.Body = {assign(0x1008, 1, 1)};
      Inner.ElseBody = {jump(0x100c, 0x1020)};
      HighStmt Outer;
      Outer.Kind = StmtKind::IfElse;
      Outer.Addr = 0x1000;
      Outer.Cond = local(0);
      Outer.Body = {Inner};
      Outer.ElseBody = {assign(0x1010, 1, 5), result(0x1014, local(1)),
                        assign(0x1020, 1, 7)};
      for (unsigned I = 0; I != Depth; ++I) {
        HighStmt Wrapper;
        Wrapper.Kind = Kind;
        Wrapper.Addr = 0x2000 + 0x10 * I;
        if (Kind == StmtKind::Switch) {
          Wrapper.SwitchExpr = HighExpr::makeConst(0, 8);
          SwitchCase Case;
          Case.Value = 0;
          Case.Body.push_back(std::move(Outer));
          Wrapper.Cases.push_back(std::move(Case));
          Wrapper.DefaultBody = {
              result(Wrapper.Addr + 4, HighExpr::makeConst(99, 8))};
        } else {
          Wrapper.Body.push_back(std::move(Outer));
          if (Kind == StmtKind::IfElse) {
            Wrapper.Cond = HighExpr::makeConst(1, 8);
            Wrapper.ElseBody = {
                result(Wrapper.Addr + 4, HighExpr::makeConst(99, 8))};
          }
        }
        Outer = std::move(Wrapper);
      }
      HighFunc F;
      F.Body = {std::move(Outer), result(0x4000, local(1))};
      for (uint64_t X : {0, 1})
        ASSERT_EQ(execute(F, X, true), X == 0 ? 5u : 1u);
      for (unsigned Round = 0; Round != 4; ++Round) {
        reduceSingleUseGotos(F.Body, /*SpliceRegions=*/true);
        for (uint64_t X : {0, 1, 2, 7})
          EXPECT_EQ(execute(F, X, true), X == 0 ? 5u : X == 1 ? 1u : 7u);
      }
      EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
    }
}

TEST(HighControlFlowSemantics, ARegionNeverSplicesIntoItsOwnDescendant) {
  for (unsigned Depth : {0u, 9u, 41u}) {
    SCOPED_TRACE(Depth);
    HighStmt Nested;
    Nested.Kind = StmtKind::Block;
    Nested.Body = {conditional(0x3010, 0x3000),
                   result(0x3014, HighExpr::makeConst(7, 8))};
    for (unsigned I = 0; I != Depth; ++I) {
      HighStmt Parent;
      Parent.Kind = StmtKind::Block;
      Parent.Addr = 0x4000 + 0x10 * I;
      Parent.Body.push_back(std::move(Nested));
      Nested = std::move(Parent);
    }
    HighStmt Region;
    Region.Kind = StmtKind::Block;
    Region.Addr = 0x3000;
    Region.Body.push_back(std::move(Nested));
    HighFunc F;
    F.Body = {result(0x1000, HighExpr::makeConst(3, 8)), std::move(Region),
              result(0x5000, HighExpr::makeConst(11, 8))};
    for (unsigned Round = 0; Round != 3; ++Round) {
      reduceSingleUseGotos(F.Body, /*SpliceRegions=*/true);
      EXPECT_EQ(execute(F, 0, true), 3u);
      EXPECT_EQ(countKind(F, StmtKind::Goto), 1u);
      unsigned Regions = 0;
      walkStmts(F.Body,
                [&](const HighStmt &S) { Regions += S.Addr == 0x3000; });
      EXPECT_EQ(Regions, 1u);
    }
  }
}

TEST(HighControlFlowSemantics, LargeDispatchMovesKeepEveryDestination) {
  // Each branch owns a long out-of-line continuation. Moving many of them
  // changes the positions and parents of the branches still to be handled.
  // Execute every dispatch choice after each pass, including the default.
  constexpr unsigned Cases = 48;
  constexpr unsigned Stores = 24;
  HighFunc F;
  for (unsigned I = 0; I < Cases; ++I) {
    auto Branch = conditional(0x1000 + 4 * I, 0x10000 + 0x100 * I);
    Branch.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(0),
                                      HighExpr::makeConst(I, 8));
    F.Body.push_back(std::move(Branch));
  }
  F.Body.push_back(result(0x2000, HighExpr::makeConst(999, 8)));
  for (unsigned I = 0; I < Cases; ++I) {
    for (unsigned J = 0; J < Stores; ++J)
      F.Body.push_back(assign(0x10000 + 0x100 * I + 4 * J, 1, I + J));
    F.Body.push_back(result(0x10000 + 0x100 * I + 4 * Stores, local(1)));
  }
  for (unsigned Round = 0; Round < 4; ++Round) {
    for (unsigned I = 0; I <= Cases; ++I)
      EXPECT_EQ(execute(F, I, true), I == Cases ? 999u : I + Stores - 1);
    reduceSingleUseGotos(F.Body, /*SpliceRegions=*/true);
  }
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
}

TEST(HighControlFlowSemantics, CaseRegionHoldingATryMovesIntoItsCase) {
  // switch (x) { case 1: goto L; } return 8;
  // L: __try { v = 3; } __except (...) { v = 4; } return v;
  // Only the case enters L, so the region moves into it whole: its __try is
  // a complete statement, and the same handler guards it wherever it stands.
  HighStmt Try;
  Try.Kind = StmtKind::SEHTry;
  Try.Addr = 0x1020;
  Try.Body = {assign(0x1020, 1, 3)};
  HighEHClause Except;
  Except.Kind = HighEHClauseKind::SEHExcept;
  Except.HandlerVA = 0x1040;
  Try.EHClauses = {Except};
  Try.EHClauseBodies = {{assign(0x1040, 1, 4)}};
  HighStmt Dispatch;
  Dispatch.Kind = StmtKind::Switch;
  Dispatch.Addr = 0x1000;
  Dispatch.SwitchExpr = local(0);
  SwitchCase One;
  One.Value = 1;
  One.Body = {jump(0x1004, 0x1020)};
  Dispatch.Cases = {One};
  HighFunc F;
  F.Body = {Dispatch, result(0x1010, HighExpr::makeConst(8, 8)), Try,
            result(0x1030, local(1))};
  for (uint64_t X : {0, 1})
    ASSERT_EQ(execute(F, X), std::optional<uint64_t>(X == 1 ? 3 : 8));
  for (int Round = 0; Round < 4 && reduceSingleUseGotos(F.Body, true); ++Round)
    ;
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  ASSERT_EQ(F.Body.front().Kind, StmtKind::Switch);
  ASSERT_EQ(F.Body.front().Cases.size(), 1u);
  const auto &Case = F.Body.front().Cases.front().Body;
  EXPECT_TRUE(std::any_of(Case.begin(), Case.end(), [](const HighStmt &S) {
    return S.Kind == StmtKind::SEHTry;
  }));
  for (uint64_t X : {0, 1})
    EXPECT_EQ(execute(F, X), std::optional<uint64_t>(X == 1 ? 3 : 8));
}

TEST(HighControlFlowSemantics, ArmThatAlwaysLeavesForTheFollowTakesTheRest) {
  // v = 9; if (x) { v = 0;
  //   if (x & 2) { switch (x) { case 3: v = 1; goto L; default: goto L; } }
  //   v = 2; }
  // L: return v;  -- the switch leaves only for L, so `v = 2` runs only when
  // `x & 2` fails: it becomes the else, and the jumps to L become breaks.
  HighStmt Dispatch;
  Dispatch.Kind = StmtKind::Switch;
  Dispatch.Addr = 0x1010;
  Dispatch.SwitchExpr = local(0);
  SwitchCase Three;
  Three.Value = 3;
  Three.Body = {assign(0x1014, 1, 1), jump(0x1018, 0x1040)};
  Dispatch.Cases = {Three};
  Dispatch.DefaultBody = {jump(0x101c, 0x1040)};
  HighStmt Inner;
  Inner.Kind = StmtKind::If;
  Inner.Addr = 0x1008;
  Inner.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(2, 8));
  Inner.Body = {Dispatch};
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Addr = 0x1000;
  Outer.Cond = local(0);
  Outer.Body = {assign(0x1004, 1, 0), Inner, assign(0x1020, 1, 2)};
  HighFunc F;
  F.Body = {assign(0x0ff8, 1, 9), Outer, result(0x1040, local(1))};
  const uint64_t Inputs[] = {0, 1, 2, 3, 6};
  const uint64_t Results[] = {9, 2, 0, 1, 0};
  for (size_t I = 0; I < 5; ++I)
    ASSERT_EQ(execute(F, Inputs[I]), Results[I]) << Inputs[I];
  for (int Round = 0; Round < 4 && breakToTheLoopFollow(F.Body); ++Round)
    ;
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  ASSERT_EQ(F.Body[1].Body.size(), 2u);
  EXPECT_EQ(F.Body[1].Body[1].Kind, StmtKind::IfElse);
  for (size_t I = 0; I < 5; ++I)
    EXPECT_EQ(execute(F, Inputs[I]), Results[I]) << Inputs[I];
}

TEST(HighControlFlowSemantics, UpdatedResultKeepsItsSharedReload) {
  // if (x) { *out = 5; goto done; } *out = 8; done: return *out;
  const auto Cell = HighExpr::makeConst(0x5000, 8);
  HighStmt Set;
  Set.Kind = StmtKind::Store;
  Set.Addr = 0x1004;
  Set.StoreAddr = Cell;
  Set.StoreVal = HighExpr::makeConst(5, 8);
  HighStmt Branch;
  Branch.Kind = StmtKind::If;
  Branch.Addr = 0x1000;
  Branch.Cond = local(0);
  Branch.Body = {Set, jump(0x1008, 0x1020)};
  Set.Addr = 0x1010;
  Set.StoreVal = HighExpr::makeConst(8, 8);
  const auto Read = HighExpr::makeLoad(Cell, NdType::makeInt(8));
  for (bool Named : {false, true}) {
    HighFunc F;
    F.Body = {Branch, Set};
    if (Named) {
      F.Body.push_back(assign(0x1020, 1, 0));
      F.Body.back().Val = Read;
      F.Body.push_back(result(0x1024, local(1)));
    } else {
      F.Body.push_back(result(0x1020, Read));
    }
    for (bool Printed : {false, true})
      EXPECT_FALSE(duplicateSmallReturnTails(F.Body, Printed));
    EXPECT_EQ(countKind(F, StmtKind::Return), 1u);
    EXPECT_EQ(execute(F, 0), 8u);
    EXPECT_EQ(execute(F, 1), 5u);
    F.Body.front().Body.front().StoreAddr = HighExpr::makeConst(0x5100, 8);
    EXPECT_TRUE(duplicateSmallReturnTails(F.Body));
  }
}

TEST(HighControlFlowSemantics, FallthroughKeepsOneFinalOutputStore) {
  // if (x) goto T; v = 9; T: tmp = v + 1; *out = tmp; return;
  auto Sum = assign(0x1020, 2, 0);
  Sum.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(1, 8));
  HighStmt Store;
  Store.Kind = StmtKind::Store;
  Store.Addr = 0x1024;
  Store.StoreAddr = HighExpr::makeConst(0x5000, 8);
  Store.StoreVal = local(2);
  HighStmt Skip;
  Skip.Kind = StmtKind::If;
  Skip.Addr = 0x1004;
  Skip.Cond = local(0);
  Skip.Body = {jump(0, 0x1020)};
  for (bool PrintedSize : {false, true}) {
    HighFunc F;
    F.Body = {assign(0x1000, 1, 4),   Skip, assign(0x1010, 1, 9), Sum, Store,
              result(0x1028, nullptr)};
    EXPECT_FALSE(duplicateSmallReturnTails(F.Body, PrintedSize));
    EXPECT_EQ(countKind(F, StmtKind::Store), 1u);
    EXPECT_EQ(countKind(F, StmtKind::Goto), 1u);
    // With no fallthrough, this is a detached exit, not a join.
    F.Body[1] = Skip;
    F.Body[2] = result(0x1010, nullptr);
    EXPECT_TRUE(duplicateSmallReturnTails(F.Body, PrintedSize));
    EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
    // A bare store has no shared calculation. Multiple writes are not a
    // single output either.
    Store.Addr = 0x1020;
    for (bool TwoWrites : {false, true}) {
      F.Body = {Skip, assign(0x1010, 2, 4), Store, result(0x1028, nullptr)};
      if (TwoWrites)
        F.Body.insert(F.Body.begin() + 3, Store);
      EXPECT_TRUE(duplicateSmallReturnTails(F.Body, PrintedSize));
      EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
    }
    Store.Addr = 0x1024;
  }
}

TEST(HighControlFlowSemantics, ReturnTailWithAStoreIsCopiedToEachJump) {
  // if (x == 1) goto T; if (x == 2) goto T; return 5;
  // T: *(0x5000) = x + 10; return *(0x5000);  -- each path runs the store
  // once, so each jump can run its own copy of the tail.
  auto Equals = [](va_t Address, uint64_t Value) {
    HighStmt S;
    S.Kind = StmtKind::If;
    S.Addr = Address;
    S.Cond = HighExpr::makeBinop(NdOp::INT_EQUAL, local(0),
                                 HighExpr::makeConst(Value, 8));
    S.Body = {jump(Address, 0x1020)};
    return S;
  };
  HighStmt Store;
  Store.Kind = StmtKind::Store;
  Store.Addr = 0x1020;
  Store.StoreAddr = HighExpr::makeConst(0x5000, 8);
  Store.StoreVal =
      HighExpr::makeBinop(NdOp::INT_ADD, local(0), HighExpr::makeConst(10, 8));
  HighFunc F;
  F.Body = {Equals(0x1000, 1), Equals(0x1008, 2),
            result(0x1010, HighExpr::makeConst(5, 8)), Store,
            result(0x1024, HighExpr::makeLoad(HighExpr::makeConst(0x5000, 8),
                                              NdType::makeInt(8)))};
  const uint64_t Inputs[] = {0, 1, 2, 3};
  const uint64_t Results[] = {5, 11, 12, 5};
  for (size_t I = 0; I < 4; ++I)
    ASSERT_EQ(execute(F, Inputs[I]), Results[I]) << Inputs[I];
  EXPECT_TRUE(duplicateSmallReturnTails(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  for (size_t I = 0; I < 4; ++I)
    EXPECT_EQ(execute(F, Inputs[I]), Results[I]) << Inputs[I];
}

TEST(HighControlFlowSemantics, ArmJumpingIntoTheOtherArmsTailSharesIt) {
  // v = 0; if (x & 1) { v = 1; X: v = v + 10; } else { v = 2; goto X; }
  // return v;  -- both arms finish with `v = v + 10`, which then runs after
  // the if/else.
  auto Add = assign(0x1008, 1, 0);
  Add.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(10, 8));
  HighStmt Split;
  Split.Kind = StmtKind::IfElse;
  Split.Addr = 0x1000;
  Split.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(1, 8));
  Split.Body = {assign(0x1004, 1, 1), Add};
  Split.ElseBody = {assign(0x100c, 1, 2), jump(0x1010, 0x1008)};
  HighFunc F;
  F.Body = {assign(0x0ff8, 1, 0), Split, result(0x1020, local(1))};
  // The interpreter resolves only top-level targets, so the jump into the
  // then arm runs only once the tail has moved.
  ASSERT_EQ(execute(F, 1), std::optional<uint64_t>(11));
  EXPECT_TRUE(hoistSharedArmTails(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  ASSERT_EQ(F.Body.size(), 4u);
  EXPECT_EQ(F.Body[2].Addr, 0x1008u);
  for (uint64_t X : {1, 2, 3, 4})
    EXPECT_EQ(execute(F, X), std::optional<uint64_t>(X & 1 ? 11 : 12)) << X;
}

TEST(HighControlFlowSemantics, HoistedTailKeepsTheLabelItsJumpCarried) {
  // v = 0; if (x & 1) { if (x & 2) goto Y; v = 1; X: v = v + 10; }
  // else { Y: goto X; }  return v;  -- the else arm's jump is itself the
  // target of a jump in the then arm, so its label stays behind as an
  // empty anchor.
  auto Add = assign(0x1008, 1, 0);
  Add.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(10, 8));
  HighStmt ToY;
  ToY.Kind = StmtKind::If;
  ToY.Addr = 0x1002;
  ToY.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(2, 8));
  ToY.Body = {jump(0x1002, 0x1010)};
  HighStmt Split;
  Split.Kind = StmtKind::IfElse;
  Split.Addr = 0x1000;
  Split.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(1, 8));
  Split.Body = {ToY, assign(0x1004, 1, 1), Add};
  Split.ElseBody = {jump(0x1010, 0x1008)};
  HighFunc F;
  F.Body = {assign(0x0ff8, 1, 0), Split, result(0x1020, local(1))};
  EXPECT_TRUE(hoistSharedArmTails(F.Body));
  ASSERT_EQ(F.Body.size(), 4u);
  EXPECT_EQ(F.Body[2].Addr, 0x1008u);
  ASSERT_EQ(F.Body[1].ElseBody.size(), 1u);
  EXPECT_EQ(F.Body[1].ElseBody[0].Kind, StmtKind::Block);
  EXPECT_EQ(F.Body[1].ElseBody[0].Addr, 0x1010u);
  EXPECT_EQ(countKind(F, StmtKind::Goto), 1u);
  // The interpreter resolves only top-level targets: run the paths that do
  // not take the jump into the else arm.
  EXPECT_EQ(execute(F, 1), std::optional<uint64_t>(11));
  EXPECT_EQ(execute(F, 2), std::optional<uint64_t>(10));
}

TEST(HighControlFlowSemantics, LoopTakesEveryBackedgeToItsHeader) {
  // 0x1100 is entered from 0x1000 and closed by two latches: the conditional
  // one at 0x1200 and the jump at 0x1300, which 0x1104 branches to.  Both
  // belong to one loop, so neither stays a jump to its header.
  HighFunc F;
  F.Entry = 0x1000;
  auto Split = conditional(0x1104, 0x1300);
  Split.Body.front().Addr = 0;
  auto Latch = conditional(0x1200, 0x1100);
  Latch.Body.front().Addr = 0;
  HighStmt Marker;
  Marker.Kind = StmtKind::Nop;
  Marker.Addr = 0x1300;
  F.Body = {assign(0x1000, 1, 0),
            assign(0x1100, 1, 7),
            Split,
            Latch,
            jump(0x1204, 0x1400),
            Marker,
            jump(0x1300, 0x1100),
            result(0x1400, local(1))};
  MedFunc Med;
  Med.Entry = F.Entry;
  Med.Blocks.resize(5);
  for (int I = 0; I < 5; ++I) {
    Med.Blocks[I].Id = I;
    Med.Blocks[I].StartAddr = 0x1000 + I * 0x100;
  }
  Med.Blocks[0].Succs = {1};
  Med.Blocks[1].Succs = {2, 3};
  Med.Blocks[2].Succs = {1, 4};
  Med.Blocks[3].Succs = {1};
  for (const auto &S : F.Body) {
    MedOp Op;
    Op.Addr = S.Addr;
    Med.Blocks[(S.Addr - 0x1000) / 0x100].Ops.push_back(Op);
  }
  detectAndConvertLoops(F, {}, Med, false);
  size_t Loops = 0, HeaderJumps = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    Loops += S.Kind == StmtKind::While;
    HeaderJumps += S.Kind == StmtKind::Goto && S.GotoTarget == 0x1100;
  });
  EXPECT_EQ(Loops, 1u);
  EXPECT_EQ(HeaderJumps, 0u);
  const auto Graph = buildHighSourceFlowGraph(F);
  for (const auto &Item : Graph.Diagnostics.Items)
    ADD_FAILURE() << Item.Reason << " at " << Item.RelatedAddress;
  EXPECT_TRUE(Graph.Diagnostics.Complete);
}

TEST(HighControlFlowSemantics, JumpToLatchExecutesItsEdgeCopy) {
  auto Med = blockFunction("latch_copy", 6);
  Med.Blocks[0].Succs = {1};
  Med.Blocks[1].Succs = {2, 5};
  Med.Blocks[2].Succs = {3, 4};
  Med.Blocks[3].Succs = {1};
  Med.Blocks[4].Succs = {1};

  auto Exit = conditional(0x1100, 0x1500);
  Exit.Cond = local(1);
  Exit.Body.front().Addr = 0;
  auto Split = conditional(0x1200, 0x1400);
  Split.Body.front().Addr = 0;
  auto Copy = assign(0x1400, 1, 7);
  Copy.IsPhiCopy = true;
  HighFunc F;
  F.Entry = Med.Entry;
  F.Body = {assign(0x1000, 1, 0),
            Exit,
            Split,
            assign(0x1300, 1, 5),
            jump(0x1300, 0x1100),
            Copy,
            jump(0x1400, 0x1100),
            result(0x1500, local(1))};
  ASSERT_EQ(execute(F, 0, true), 5u);
  ASSERT_EQ(execute(F, 1, true), 7u);
  detectAndConvertLoops(F, {}, Med, false);

  ASSERT_EQ(countKind(F, StmtKind::While), 1u);
  const auto Graph = buildHighSourceFlowGraph(F);
  ASSERT_TRUE(Graph.Diagnostics.Complete);
  auto ToCopy = std::find_if(
      Graph.Nodes.begin(), Graph.Nodes.end(), [](const auto &Node) {
        return Node.Statement && Node.Statement->Kind == StmtKind::Goto &&
               Node.Statement->GotoTarget == 0x1400;
      });
  ASSERT_NE(ToCopy, Graph.Nodes.end());
  ASSERT_EQ(ToCopy->Successors.size(), 1u);
  const auto *Target = Graph.Nodes[ToCopy->Successors.front()].Statement;
  ASSERT_TRUE(Target);
  EXPECT_TRUE(Target->IsPhiCopy);
  EXPECT_EQ(Target->Addr, Copy.Addr);
}

TEST(HighControlFlowSemantics, ElseJumpToALabelInAnotherListStays) {
  // if (x & 1) { } else { if (x & 2) v = 1; else { v = 0; goto L; } w = 2;
  // return w; }  L: return 0;  -- L (0x10c7) lies 9 bytes before `w = 2`
  // (0x10d0) but in the outer list, so the else jump never runs into w.
  auto Bit = [](uint64_t Mask) {
    return HighExpr::makeBinop(NdOp::INT_AND, local(0),
                               HighExpr::makeConst(Mask, 8));
  };
  auto Copy = assign(0x10c5, 1, 0);
  Copy.IsPhiCopy = true;
  HighStmt Inner;
  Inner.Kind = StmtKind::IfElse;
  Inner.Addr = 0x10c5;
  Inner.Cond = Bit(2);
  Inner.Body = {assign(0x10c5, 1, 1)};
  Inner.ElseBody = {Copy, jump(0, 0x10c7)};
  HighStmt Outer;
  Outer.Kind = StmtKind::IfElse;
  Outer.Addr = 0x1080;
  Outer.Cond = Bit(1);
  Outer.Body = {assign(0x1082, 2, 0)};
  Outer.ElseBody = {Inner, assign(0x10d0, 2, 2), result(0x10d4, local(2))};
  HighStmt Label;
  Label.Kind = StmtKind::Block;
  Label.Addr = 0x10c7;
  HighFunc F;
  F.Body = {Outer, Label, result(0x10c9, HighExpr::makeConst(0, 8))};
  const uint64_t Expected[] = {0, 0, 2, 0};
  for (uint64_t X : {0u, 1u, 2u, 3u})
    ASSERT_EQ(execute(F, X, true), Expected[X]) << X;
  invertSkipGotos(F);
  for (uint64_t X : {0u, 1u, 2u, 3u})
    EXPECT_EQ(execute(F, X, true), Expected[X]) << X;
}

TEST(HighControlFlowSemantics,
     JoinDefaultStaysWithTheRestOfAnEnteredInstruction) {
  // if (x & 1) { if (x & 2) goto D; v = x + 7; goto J; }
  // D: v = x + 5; w = v;  J: return v;  -- the copy shares the default's
  // instruction, so a default moved into an else arm would leave the jump to
  // D landing on the copy without running the default.
  auto Bit = [](uint64_t Mask) {
    return HighExpr::makeBinop(NdOp::INT_AND, local(0),
                               HighExpr::makeConst(Mask, 8));
  };
  auto Plus = [](uint64_t Addend) {
    return HighExpr::makeBinop(NdOp::INT_ADD, local(0),
                               HighExpr::makeConst(Addend, 8));
  };
  HighStmt Enter;
  Enter.Kind = StmtKind::If;
  Enter.Addr = 0x1004;
  Enter.Cond = Bit(2);
  Enter.Body = {jump(0x1004, 0x1020)};
  auto Write = assign(0x1008, 1, 0);
  Write.Val = Plus(7);
  HighStmt Prev;
  Prev.Kind = StmtKind::If;
  Prev.Addr = 0x1000;
  Prev.Cond = Bit(1);
  Prev.Body = {Enter, Write, jump(0x100c, 0x1030)};
  auto Default = assign(0x1020, 1, 0);
  Default.Val = Plus(5);
  auto Copy = assign(0x1020, 2, 0);
  Copy.Val = local(1);
  Copy.IsPhiCopy = true;
  HighStmt Label;
  Label.Kind = StmtKind::Block;
  Label.Addr = 0x1030;
  HighFunc F;
  F.Body = {Prev, Default, Copy, Label, result(0x1034, local(1))};
  const uint64_t Expected[] = {5, 8, 7, 8};
  for (uint64_t X : {0u, 1u, 2u, 3u})
    ASSERT_EQ(execute(F, X, true), Expected[X]) << X;
  sinkJoinDefaultsLate(F);
  for (uint64_t X : {0u, 1u, 2u, 3u})
    EXPECT_EQ(execute(F, X, true), Expected[X]) << X;
}

namespace {
/// The statement lists holding a statement at \p Address.
std::set<const std::vector<HighStmt> *>
listsHolding(const std::vector<HighStmt> &Body, va_t Address) {
  std::set<const std::vector<HighStmt> *> Lists;
  std::function<void(const std::vector<HighStmt> &)> Visit =
      [&](const std::vector<HighStmt> &L) {
        for (const HighStmt &S : L) {
          if (S.Addr == Address)
            Lists.insert(&L);
          Visit(S.Body);
          Visit(S.ElseBody);
        }
      };
  Visit(Body);
  return Lists;
}
} // namespace

TEST(HighControlFlowSemantics, SharedArmSuffixKeepsAnEnteredInstructionWhole) {
  // if (x & 4) goto L;  if (x & 1) { w = 1; v = 9; } else { L: u = 2; v = 9; }
  // -- both arms end in v = 9, but the else copy is the second statement of
  // the instruction at L.  Moving it out alone would leave a jump to L able
  // to land after the if/else without running u = 2.
  auto Bit = [](uint64_t Mask) {
    return HighExpr::makeBinop(NdOp::INT_AND, local(0),
                               HighExpr::makeConst(Mask, 8));
  };
  HighStmt Enter;
  Enter.Kind = StmtKind::If;
  Enter.Addr = 0x1000;
  Enter.Cond = Bit(4);
  Enter.Body = {jump(0x1000, 0x1020)};
  auto ThenCopy = assign(0x100c, 1, 9);
  ThenCopy.IsPhiCopy = true;
  auto ElseCopy = assign(0x1020, 1, 9);
  ElseCopy.IsPhiCopy = true;
  HighStmt Split;
  Split.Kind = StmtKind::IfElse;
  Split.Addr = 0x1004;
  Split.Cond = Bit(1);
  Split.Body = {assign(0x1008, 2, 1), ThenCopy};
  Split.ElseBody = {assign(0x1020, 3, 2), ElseCopy};
  HighFunc Structured;
  Structured.Body = {Enter, Split, result(0x1030, local(1))};
  HighFunc Inverted = Structured;
  structureIfElse(Structured, 10);
  EXPECT_EQ(listsHolding(Structured.Body, 0x1020).size(), 1u);
  invertSkipGotos(Inverted);
  EXPECT_EQ(listsHolding(Inverted.Body, 0x1020).size(), 1u);
}

TEST(HighControlFlowSemantics, ArmsWithoutASharedSuffixKeepTheirUndefCopies) {
  // if (x & 1) { a = 1; v = undef; } else { b = 2; }  -- nothing is shared,
  // so the arms stay as they are: the undef copy still gives v its join
  // value on that path.
  HighStmt Pad;
  Pad.Kind = StmtKind::Assign;
  Pad.Addr = 0x1008;
  Pad.IsPhiCopy = true;
  Pad.Dst = local(3);
  Pad.Val = HighExpr::makeUndef(8);
  HighStmt Arms;
  Arms.Kind = StmtKind::IfElse;
  Arms.Addr = 0x1000;
  Arms.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(1, 8));
  Arms.Body = {assign(0x1004, 1, 1), Pad};
  Arms.ElseBody = {assign(0x1010, 2, 2)};
  HighFunc F;
  F.Body = {Arms, result(0x1020, local(3))};
  structureIfElse(F, 10);
  size_t UndefCopies = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    UndefCopies +=
        S.Kind == StmtKind::Assign && S.Val && S.Val->Kind == ExprKind::Undef;
  });
  EXPECT_EQ(UndefCopies, 1u);
}

TEST(HighControlFlowSemantics, MatchingUndefCopiesLeaveTheArmsTogether) {
  // if (x & 1) { a = 1; v = x + 1; w = undef; }
  // else { b = 2; v = x + 1; w = undef; }  -- both copies of the shared
  // suffix move out, the undef one included: every path still gives w its
  // join value.
  auto Pad = [](va_t Address) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Addr = Address;
    S.IsPhiCopy = true;
    S.Dst = local(3);
    S.Val = HighExpr::makeUndef(8);
    return S;
  };
  auto Join = [](va_t Address) {
    auto S = assign(Address, 2, 0);
    S.IsPhiCopy = true;
    S.Val =
        HighExpr::makeBinop(NdOp::INT_ADD, local(0), HighExpr::makeConst(1, 8));
    return S;
  };
  HighStmt Arms;
  Arms.Kind = StmtKind::IfElse;
  Arms.Addr = 0x1000;
  Arms.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(1, 8));
  Arms.Body = {assign(0x1004, 1, 1), Join(0x1008), Pad(0x1008)};
  Arms.ElseBody = {assign(0x1010, 4, 2), Join(0x1014), Pad(0x1014)};
  HighFunc F;
  F.Body = {Arms, result(0x1020, local(3))};
  structureIfElse(F, 10);
  size_t UndefCopies = 0, JoinCopies = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    UndefCopies +=
        S.Kind == StmtKind::Assign && S.Val && S.Val->Kind == ExprKind::Undef;
    JoinCopies +=
        S.Kind == StmtKind::Assign && S.Val && S.Val->Kind == ExprKind::BinOp;
  });
  EXPECT_EQ(UndefCopies, 1u);
  EXPECT_EQ(JoinCopies, 1u);
}

TEST(HighControlFlowSemantics, MatchingUndefCopiesAloneStayInTheirArms) {
  // if (x & 1) { a = 1; w = undef; } else { b = 2; w = undef; }  -- with
  // no value to move along, the undef copies stay where they are.
  auto Pad = [](va_t Address) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Addr = Address;
    S.IsPhiCopy = true;
    S.Dst = local(3);
    S.Val = HighExpr::makeUndef(8);
    return S;
  };
  HighStmt Arms;
  Arms.Kind = StmtKind::IfElse;
  Arms.Addr = 0x1000;
  Arms.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(1, 8));
  Arms.Body = {assign(0x1004, 1, 1), Pad(0x1008)};
  Arms.ElseBody = {assign(0x1010, 4, 2), Pad(0x1014)};
  HighFunc F;
  F.Body = {Arms, result(0x1020, local(3))};
  structureIfElse(F, 10);
  size_t UndefCopies = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    UndefCopies +=
        S.Kind == StmtKind::Assign && S.Val && S.Val->Kind == ExprKind::Undef;
  });
  EXPECT_EQ(UndefCopies, 2u);
}

TEST(HighControlFlowSemantics, UndefCopyAheadOfASharedSuffixStays) {
  // if (x & 1) { a = 1; w = undef; v = x + 1; } else { b = 2; v = x + 1; }
  // -- v = x + 1 moves out; the then arm's w = undef runs before it either
  // way, so it stays and w keeps its join value on that path.
  HighStmt Pad;
  Pad.Kind = StmtKind::Assign;
  Pad.Addr = 0x1006;
  Pad.IsPhiCopy = true;
  Pad.Dst = local(3);
  Pad.Val = HighExpr::makeUndef(8);
  auto Join = [](va_t Address) {
    auto S = assign(Address, 2, 0);
    S.IsPhiCopy = true;
    S.Val =
        HighExpr::makeBinop(NdOp::INT_ADD, local(0), HighExpr::makeConst(1, 8));
    return S;
  };
  HighStmt Arms;
  Arms.Kind = StmtKind::IfElse;
  Arms.Addr = 0x1000;
  Arms.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(1, 8));
  Arms.Body = {assign(0x1004, 1, 1), Pad, Join(0x1008)};
  Arms.ElseBody = {assign(0x1010, 4, 2), Join(0x1014)};
  HighFunc F;
  F.Body = {Arms, result(0x1020, local(2))};
  structureIfElse(F, 10);
  size_t UndefCopies = 0, JoinCopies = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    UndefCopies +=
        S.Kind == StmtKind::Assign && S.Val && S.Val->Kind == ExprKind::Undef;
    JoinCopies +=
        S.Kind == StmtKind::Assign && S.Val && S.Val->Kind == ExprKind::BinOp;
  });
  EXPECT_EQ(UndefCopies, 1u);
  EXPECT_EQ(JoinCopies, 1u);
}

TEST(HighControlFlowSemantics, JoinDefaultLeavesAnArmThatJumpsWithinItself) {
  // H: n = n + 1;  if (x & 1) { if (x & 2) goto W; goto L; W: v = n + 7;
  // return v; L: if (n < 3) goto H; }  v = x + 100;  return v;
  // -- the arm's `goto L` lands later in the same arm, so the path through
  // L runs on into the default, and `goto H` is the loop's back edge, not a
  // jump past the default.
  auto Plus = [](int Id, uint64_t Addend) {
    return HighExpr::makeBinop(NdOp::INT_ADD, local(Id),
                               HighExpr::makeConst(Addend, 8));
  };
  auto Bit = [](uint64_t Mask) {
    return HighExpr::makeBinop(NdOp::INT_AND, local(0),
                               HighExpr::makeConst(Mask, 8));
  };
  auto Count = assign(0x1000, 4, 0);
  Count.Val = Plus(4, 1);
  HighStmt Skip;
  Skip.Kind = StmtKind::If;
  Skip.Addr = 0x1008;
  Skip.Cond = Bit(2);
  Skip.Body = {jump(0x1008, 0x1010)};
  auto Write = assign(0x1010, 1, 0);
  Write.Val = Plus(4, 7);
  HighStmt Latch;
  Latch.Kind = StmtKind::Block;
  Latch.Addr = 0x1018;
  HighStmt Back;
  Back.Kind = StmtKind::If;
  Back.Addr = 0x101c;
  Back.Cond =
      HighExpr::makeBinop(NdOp::INT_LESS, local(4), HighExpr::makeConst(3, 8));
  Back.Body = {jump(0x101c, 0x1000)};
  HighStmt Arm;
  Arm.Kind = StmtKind::If;
  Arm.Addr = 0x1004;
  Arm.Cond = Bit(1);
  Arm.Body = {
      Skip, jump(0x100c, 0x1018), Write, result(0x1014, local(1)), Latch, Back};
  auto Default = assign(0x1020, 1, 0);
  Default.Val = Plus(0, 100);
  HighFunc F;
  F.Body = {assign(0x0ff0, 4, 0), Count, Arm, Default,
            result(0x1024, local(1))};
  auto BackEdges = [&] {
    size_t Edges = 0;
    walkStmts(F.Body, [&](const HighStmt &S) {
      Edges += S.Kind == StmtKind::Goto && S.GotoTarget == 0x1000;
    });
    return Edges;
  };
  EXPECT_FALSE(sinkJoinDefaultsLate(F));
  EXPECT_EQ(BackEdges(), 1u);
  EXPECT_EQ(F.Body.size(), 5u);
}

/// Two tests branch to one cold block placed far past the function, which
/// jumps back to the join: `r = 5; if (x & 1 || x & 2) { r = 7; ... }`.  The
/// join and the cold block each do more than a tail copy may repeat.
MedFunc sharedColdBlock() {
  const Arch Architecture = Arch::X64;
  const auto &TRI = getTargetRegInfo(Architecture);
  MedFunc M;
  M.Entry = 0x1000;
  M.Name = "shared_cold_block";
  M.ReturnType = NdType::makeInt(8, false);
  auto Input = machineValue(0, Architecture);
  Input.Kind = MedVar::Param;
  Input.RegOff = TRI.IntParamRegs[0];
  M.Params = {Input};
  auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
  auto Flag = [&](int Id) {
    auto V = machineValue(Id, Architecture);
    V.Size = 1;
    return V;
  };
  auto Result = [&](int Version) {
    auto V = machineValue(9, Architecture);
    V.Kind = MedVar::Reg;
    V.RegOff = TRI.IntReturnReg;
    V.SSAVer = Version;
    return V;
  };
  auto Stores = [&](va_t At, uint64_t Base) {
    std::vector<MedOp> Ops;
    for (unsigned K = 0; K < 6; ++K)
      Ops.push_back(
          operation(NdOp::STORE, At + K * 4, {}, {C(Base + K * 8), C(K)}));
    return Ops;
  };
  const va_t Starts[] = {0x1000, 0x1100, 0x1200, 0x9000};
  M.Blocks.resize(4);
  for (int I = 0; I < 4; ++I) {
    M.Blocks[I].Id = I;
    M.Blocks[I].StartAddr = Starts[I];
    M.Blocks[I].EndAddr = Starts[I] + 0x40;
  }
  auto Low = machineValue(1, Architecture),
       High = machineValue(3, Architecture);
  M.Blocks[0].Succs = {3, 1};
  M.Blocks[0].Ops = {
      operation(NdOp::COPY, 0x1000, Result(1), {C(5)}),
      operation(NdOp::INT_AND, 0x1004, Low, {Input, C(1)}),
      operation(NdOp::INT_NOTEQUAL, 0x1008, Flag(2), {Low, C(0)}),
      operation(NdOp::COND_BR, 0x100c, {}, {C(0x9000), Flag(2)})};
  M.Blocks[1].Preds = {0};
  M.Blocks[1].Succs = {3, 2};
  M.Blocks[1].Ops = {
      operation(NdOp::INT_AND, 0x1100, High, {Input, C(2)}),
      operation(NdOp::INT_NOTEQUAL, 0x1104, Flag(4), {High, C(0)}),
      operation(NdOp::COND_BR, 0x1108, {}, {C(0x9000), Flag(4)})};
  M.Blocks[2].Preds = {1, 3};
  M.Blocks[2].Phis = {{Result(3), {{1, Result(1)}, {3, Result(2)}}}};
  M.Blocks[2].Ops = Stores(0x1200, 0x8000);
  M.Blocks[2].Ops.push_back(operation(NdOp::RETURN, 0x1230, {}, {Result(3)}));
  M.Blocks[3].Preds = {0, 1};
  M.Blocks[3].Succs = {2};
  M.Blocks[3].Ops = {operation(NdOp::COPY, 0x9000, Result(2), {C(7)})};
  for (MedOp &Op : Stores(0x9004, 0x8100))
    M.Blocks[3].Ops.push_back(std::move(Op));
  M.Blocks[3].Ops.push_back(operation(NdOp::BRANCH, 0x9030, {}, {C(0x1200)}));
  return M;
}

TEST(HighControlFlowSemantics, ColdBlockSharedByTwoBranchesRunsBeforeItsJoin) {
  const auto F = MedToHighConverter().convert(sharedColdBlock(), Arch::X64);
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  for (uint64_t X : {0u, 1u, 2u, 3u}) {
    SCOPED_TRACE(X);
    EXPECT_NO_THROW(EXPECT_EQ(execute(F, X, true), X ? 7u : 5u));
  }
}

TEST(HighControlFlowSemantics, BlockLayoutFollowsForwardEdgesUnlessUnsure) {
  MedFunc M = sharedColdBlock();
  EXPECT_EQ(highBlockLayout(M, {}), (std::vector<int>{0, 1, 3, 2}));
  // An exception handler's regions follow addresses.
  MedFunc Handled = M;
  Handled.ExceptionMetadata.emplace();
  Handled.ExceptionMetadata->PersonalityVA = 0x5000;
  EXPECT_EQ(highBlockLayout(Handled, {}), (std::vector<int>{0, 1, 2, 3}));
  Handled.ExceptionMetadata->Personality =
      ExceptionPersonality::CSpecificHandler;
  Handled.ExceptionMetadata->SEH.emplace();
  Handled.ExceptionMetadata->SEH->Scopes.push_back({{0x1100, 0x1140}});
  // A frame with only SEH scopes keeps reverse postorder, which leaves the
  // guarded block in one piece; address order when asked for, or when
  // reverse postorder would split a guarded range (the cold block 3 between
  // blocks 1 and 2).
  EXPECT_EQ(highBlockLayout(Handled, {}), (std::vector<int>{0, 1, 3, 2}));
  EXPECT_EQ(highBlockLayout(Handled, {}, /*SEHReversePostorder=*/false),
            (std::vector<int>{0, 1, 2, 3}));
  Handled.ExceptionMetadata->SEH->Scopes.front().GuardedRange = {0x1100,
                                                                 0x1300};
  EXPECT_EQ(highBlockLayout(Handled, {}), (std::vector<int>{0, 1, 2, 3}));
  // A frame that only unwinds has no region to keep: the stack-cookie check,
  // or a personality with no table NeverD reads.
  for (ExceptionPersonality Kind :
       {ExceptionPersonality::GSHandlerCheck, ExceptionPersonality::Unknown}) {
    MedFunc Unwinds = M;
    Unwinds.ExceptionMetadata.emplace();
    Unwinds.ExceptionMetadata->PersonalityVA = 0x5000;
    Unwinds.ExceptionMetadata->Personality = Kind;
    EXPECT_EQ(highBlockLayout(Unwinds, {}), (std::vector<int>{0, 1, 3, 2}));
  }
  // So does a block whose fall-through successor is unknown.
  MedFunc Unknown = M;
  Unknown.Blocks[1].Ops.back().Inputs[0] = MedVar::makeConst(0x7000, 8);
  EXPECT_EQ(highBlockLayout(Unknown, {}), (std::vector<int>{0, 1, 2, 3}));
}

/// An ARM conditional branch lifts as a guard and an effect at one address;
/// MedPredicatedEffects splits the effect into a block numbered last whose
/// entry is the guard's instruction:
/// `r = 5; if (x == 10) goto L; goto J; L: r = 7; J: return r;`.
MedFunc splitPredicatedBranch() {
  const Arch Architecture = Arch::ARM;
  const auto &TRI = getTargetRegInfo(Architecture);
  MedFunc M;
  M.Entry = 0x1000;
  M.Name = "split_predicated_branch";
  M.ReturnType = NdType::makeInt(4, false);
  auto Input = machineValue(0, Architecture);
  Input.Kind = MedVar::Param;
  Input.Size = 4;
  Input.RegOff = TRI.IntParamRegs[0];
  M.Params = {Input};
  auto C = [](uint64_t V) { return MedVar::makeConst(V, 4); };
  auto Flag = machineValue(2, Architecture);
  Flag.Size = 1;
  auto Result = [&](int Version) {
    auto V = machineValue(9, Architecture);
    V.Kind = MedVar::Reg;
    V.RegOff = TRI.IntReturnReg;
    V.Size = 4;
    V.SSAVer = Version;
    return V;
  };
  const va_t Starts[] = {0x1000, 0x1008, 0x1010, 0x1006};
  const va_t Ends[] = {0x1008, 0x1010, 0x1020, 0x1008};
  M.Blocks.resize(4);
  for (int I = 0; I < 4; ++I) {
    M.Blocks[I].Id = I;
    M.Blocks[I].StartAddr = Starts[I];
    M.Blocks[I].EndAddr = Ends[I];
  }
  // The guard instruction tests its predicate and skips the branch effect
  // when the predicate fails.
  M.Blocks[0].Succs = {1, 3};
  M.Blocks[0].Ops = {operation(NdOp::COPY, 0x1000, Result(1), {C(5)}),
                     operation(NdOp::INT_EQUAL, 0x1006, Flag, {Input, C(10)}),
                     operation(NdOp::COND_BR, 0x1006, {}, {C(0x1008), Flag})};
  M.Blocks[1].Preds = {0};
  M.Blocks[1].Succs = {2};
  M.Blocks[1].Ops = {operation(NdOp::COPY, 0x1008, Result(2), {C(7)})};
  M.Blocks[2].Preds = {1, 3};
  M.Blocks[2].Phis = {{Result(3), {{1, Result(2)}, {3, Result(1)}}}};
  M.Blocks[2].Ops = {operation(NdOp::RETURN, 0x1010, {}, {Result(3)})};
  M.Blocks[3].Preds = {0};
  M.Blocks[3].Succs = {2};
  M.Blocks[3].Ops = {operation(NdOp::BRANCH, 0x1006, {}, {C(0x1010)})};
  return M;
}

TEST(HighControlFlowSemantics, SplitInstructionBlockFollowsItsGuard) {
  MedFunc M = splitPredicatedBranch();
  // A table-driven handler keeps address order, so the effect block must
  // still follow its guard: a jump to it would name the guard instruction
  // and run the test again.
  M.ExceptionMetadata.emplace();
  M.ExceptionMetadata->PersonalityVA = 0x5000;
  EXPECT_EQ(highBlockLayout(M, {}, /*SEHReversePostorder=*/false),
            (std::vector<int>{0, 3, 1, 2}));
  const auto F = MedToHighConverter().convert(M, Arch::ARM);
  EXPECT_EQ(countKind(F, StmtKind::DoWhile), 0u);
  EXPECT_EQ(countKind(F, StmtKind::While), 0u);
  for (uint64_t X : {0u, 10u, 11u}) {
    SCOPED_TRACE(X);
    EXPECT_NO_THROW(EXPECT_EQ(execute(F, X, true), X == 10 ? 7u : 5u));
  }
}

TEST(HighControlFlowSemantics, GuardEffectPrecedesAnEarlierSkipTarget) {
  // The skipped-to block can live below the guard (e.g. a replacement
  // sequence). Jumping back to the effect address would retest the guard.
  MedFunc M = splitPredicatedBranch();
  M.Blocks.back().Role = MedBlockRole::PredicatedEffect;
  M.Blocks[0].Ops.back().Inputs[0] = MedVar::makeConst(0xf00, 4);
  M.Blocks[1].StartAddr = M.Blocks[1].Ops.front().Addr = 0xf00;
  M.Blocks[1].EndAddr = 0xf08;
  EXPECT_EQ(highBlockLayout(M, {}), (std::vector<int>{0, 3, 1, 2}));
  const auto F = MedToHighConverter().convert(M, Arch::ARM);
  EXPECT_EQ(countKind(F, StmtKind::DoWhile), 0u);
  EXPECT_EQ(countKind(F, StmtKind::While), 0u);
  for (uint64_t X : {0u, 10u, 11u}) {
    SCOPED_TRACE(X);
    EXPECT_NO_THROW(EXPECT_EQ(execute(F, X, true), X == 10 ? 7u : 5u));
  }
}

TEST(HighControlFlowSemantics, SplitBranchInAHandlerRunsItsEffectOnce) {
  // Put the split branch behind an exception edge. The normal walk cannot
  // reach either half, and only the guard owns the instruction's address.
  MedFunc M = splitPredicatedBranch();
  M.Blocks.back().Role = MedBlockRole::PredicatedEffect;
  for (auto &B : M.Blocks) {
    ++B.Id;
    for (int &P : B.Preds)
      ++P;
    for (int &S : B.Succs)
      ++S;
    for (auto &Phi : B.Phis)
      for (auto &Arg : Phi.Args)
        ++Arg.first;
  }
  MedBlock Entry;
  Entry.Id = 0;
  Entry.StartAddr = M.Entry = 0xff0;
  Entry.EndAddr = 0xff8;
  Entry.Ops = {operation(NdOp::CALL, 0xff0, {}, {MedVar::makeConst(0x2000, 4)}),
               operation(NdOp::RETURN, 0xff4, {}, {MedVar::makeConst(3, 4)})};
  ExceptionalEdge Edge;
  Edge.Kind = ExceptionalEdgeKind::SEHHandler;
  Edge.TargetVA = 0x1000;
  Edge.BlockId = 1;
  Entry.ExceptionalSuccs = {Edge};
  Edge.BlockId = 0;
  M.Blocks.front().ExceptionalPreds = {Edge};
  M.Blocks.insert(M.Blocks.begin(), std::move(Entry));
  auto &EH = M.ExceptionMetadata.emplace();
  EH.PersonalityVA = 0x5000;
  EH.Personality = ExceptionPersonality::CSpecificHandler;
  EH.CodeRange = {0xff0, 0x1014};
  EH.SEH.emplace().Scopes.push_back(
      {{0xff0, 0xff4}, SEHScopeKind::CatchAll, 1, 0x1000, 0x1000});
  EXPECT_EQ(highBlockLayout(M, {}), (std::vector<int>{0, 1, 4, 2, 3}));
  auto F = MedToHighConverter().convert(M, Arch::ARM);
  EXPECT_EQ(countKind(F, StmtKind::While), 0u);
  EXPECT_EQ(countKind(F, StmtKind::DoWhile), 0u);
  // Simulate dispatch at the call, exercising both arms of the test.
  ASSERT_EQ(countKind(F, StmtKind::Call), 1u);
  walkStmts(F.Body, [](HighStmt &S) {
    if (S.Kind == StmtKind::Call)
      S = jump(S.Addr, 0x1000);
  });
  for (uint64_t X : {0u, 10u, 11u})
    EXPECT_NO_THROW(EXPECT_EQ(execute(F, X, true), X == 10 ? 7u : 5u));
}

TEST(HighControlFlowSemantics, UnreachableCleanupDropsCodeAfterAnEndlessLoop) {
  // while (1) { if (x) return 1; v = 2; }  return v;  -- the loop has no
  // break of its own, so nothing reaches the trailing return.
  HighStmt Exit = conditional(0x1000, 0);
  Exit.Body = {result(0x1000, HighExpr::makeConst(1, 8))};
  HighStmt Loop;
  Loop.Kind = StmtKind::While;
  Loop.Body = {Exit, assign(0x1004, 1, 2)};
  HighFunc F;
  F.Body = {Loop, result(0x1010, local(1))};
  removeUnreachableCode(F.Body);
  ASSERT_EQ(F.Body.size(), 1u);
  EXPECT_EQ(F.Body.front().Kind, StmtKind::While);
  // A break of its own lets the loop fall through: the return stays.
  F.Body.front().Body.push_back(HighStmt());
  F.Body.front().Body.back().Kind = StmtKind::Break;
  F.Body.push_back(result(0x1010, local(1)));
  removeUnreachableCode(F.Body);
  EXPECT_EQ(F.Body.size(), 2u);
}

TEST(HighControlFlowSemantics, NestedExitCopiesTheSmallTailItSkips) {
  // v = 0; if (x) { v = 1; if (x == 2) { v = 5; goto X; } v += 10; }
  // v += 100; X: return v;  -- the exit skips `v += 10` and `v += 100`:
  // `v += 10` moves under `else`, and a copy of `v += 100` goes on each
  // path that does not exit.
  auto Add = [](va_t At, uint64_t K) {
    HighStmt S = assign(At, 1, 0);
    S.Val =
        HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(K, 8));
    return S;
  };
  HighStmt Inner;
  Inner.Kind = StmtKind::If;
  Inner.Addr = 0x1008;
  Inner.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(2, 8));
  Inner.Body = {assign(0x100c, 1, 5), jump(0x1010, 0x1030)};
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Addr = 0x1000;
  Outer.Cond = local(0);
  Outer.Body = {assign(0x1004, 1, 1), Inner, Add(0x1014, 10)};
  HighFunc F;
  F.Body = {assign(0x0ffc, 1, 0), Outer, Add(0x1020, 100),
            result(0x1030, local(1))};
  auto Expected = [](uint64_t X) { return X == 0 ? 100u : X == 2 ? 5u : 111u; };
  for (uint64_t X : {0, 1, 2})
    ASSERT_EQ(execute(F, X), std::optional<uint64_t>(Expected(X)));
  for (int Round = 0; Round < 4 && reduceSingleUseGotos(F.Body, true); ++Round)
    ;
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  for (uint64_t X : {0, 1, 2})
    EXPECT_EQ(execute(F, X), std::optional<uint64_t>(Expected(X)));
}

TEST(HighControlFlowSemantics, ThreeLevelExitCopiesEachSkippedTail) {
  // v = 0; if (x) { v += 1; if (x != 1) { v += 2;
  //   if (x == 3) { v = 50; goto X; } v += 4; } v += 8; }
  // v += 100; X: return v;
  // Each level's other arm keeps running the tails above it and the code
  // before X; only the exit skips them.
  auto Add = [](va_t At, uint64_t K) {
    HighStmt S = assign(At, 1, 0);
    S.Val =
        HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(K, 8));
    return S;
  };
  auto Test = [](va_t At, NdOp Op, uint64_t K, std::vector<HighStmt> Body) {
    HighStmt S;
    S.Kind = StmtKind::If;
    S.Addr = At;
    S.Cond = HighExpr::makeBinop(Op, local(0), HighExpr::makeConst(K, 8));
    S.Body = std::move(Body);
    return S;
  };
  HighStmt Third = Test(0x1010, NdOp::INT_EQUAL, 3,
                        {assign(0x1014, 1, 50), jump(0x1018, 0x1040)});
  HighStmt Second = Test(0x1008, NdOp::INT_NOTEQUAL, 1,
                         {Add(0x100c, 2), Third, Add(0x101c, 4)});
  HighStmt First = Test(0x1000, NdOp::INT_NOTEQUAL, 0,
                        {Add(0x1004, 1), Second, Add(0x1020, 8)});
  HighFunc F;
  F.Body = {assign(0x0ffc, 1, 0), First, Add(0x1030, 100),
            result(0x1040, local(1))};
  auto Expected = [](uint64_t X) -> uint64_t {
    switch (X) {
    case 0:
      return 100;
    case 1:
      return 109;
    case 3:
      return 50;
    default:
      return 115;
    }
  };
  for (uint64_t X : {0, 1, 2, 3, 4})
    ASSERT_EQ(execute(F, X), std::optional<uint64_t>(Expected(X)));
  for (int Round = 0; Round < 4 && reduceSingleUseGotos(F.Body, true); ++Round)
    ;
  EXPECT_EQ(countKind(F, StmtKind::Goto), 0u);
  for (uint64_t X : {0, 1, 2, 3, 4})
    EXPECT_EQ(execute(F, X), std::optional<uint64_t>(Expected(X)));
}

TEST(HighControlFlowSemantics, NestedExitToASharedLabelCopiesItsTail) {
  // v = 0; if (x == 9) goto X; if (x) { if (x == 2) { v = 5; goto X; }
  // v += 10; } v += 100; X: return v;  -- X has another jump; it lands after
  // the copied `v += 100` as before, and only the nested exit goes away.
  auto Add = [](va_t At, uint64_t K) {
    HighStmt S = assign(At, 1, 0);
    S.Val =
        HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(K, 8));
    return S;
  };
  HighStmt Early = conditional(0x0ff8, 0x1030);
  Early.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(9, 8));
  HighStmt Inner;
  Inner.Kind = StmtKind::If;
  Inner.Addr = 0x1008;
  Inner.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(2, 8));
  Inner.Body = {assign(0x100c, 1, 5), jump(0x1010, 0x1030)};
  HighStmt Outer;
  Outer.Kind = StmtKind::If;
  Outer.Addr = 0x1000;
  Outer.Cond = local(0);
  Outer.Body = {Inner, Add(0x1014, 10)};
  HighFunc F;
  F.Body = {assign(0x0ff0, 1, 0), Early, Outer, Add(0x1020, 100),
            result(0x1030, local(1))};
  auto Expected = [](uint64_t X) -> uint64_t {
    return X == 9 ? 0 : X == 2 ? 5 : X == 0 ? 100 : 110;
  };
  for (uint64_t X : {0, 1, 2, 9})
    ASSERT_EQ(execute(F, X), std::optional<uint64_t>(Expected(X)));
  for (int Round = 0; Round < 4 && reduceSingleUseGotos(F.Body, true); ++Round)
    ;
  unsigned Exits = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    Exits += S.Kind == StmtKind::Goto && S.GotoTarget == 0x1030;
  });
  EXPECT_LE(Exits, 1u);
  for (uint64_t X : {0, 1, 2, 9})
    EXPECT_EQ(execute(F, X), std::optional<uint64_t>(Expected(X)));
}

TEST(HighControlFlowSemantics, PlainBlocksSpliceIntoTheirList) {
  // goto L; { v = 1; L: v = 2; } return v;  -- the block only groups its
  // statements, so they join the enclosing list and the jump stays there.
  HighStmt Group;
  Group.Kind = StmtKind::Block;
  Group.Addr = 0x1008;
  Group.Body = {assign(0x1008, 1, 1), assign(0x1010, 1, 2)};
  HighFunc F;
  F.Body = {jump(0x1000, 0x1010), Group, result(0x1020, local(1))};
  EXPECT_TRUE(flattenBlocks(F.Body));
  EXPECT_EQ(countKind(F, StmtKind::Block), 0u);
  ASSERT_EQ(F.Body.size(), 4u);
  EXPECT_EQ(F.Body[2].Addr, 0x1010u);
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(2));
}

TEST(HighControlFlowSemantics, FlattenKeepsDispatcherBeforeGroupedEffects) {
  // A coalesced instruction owns the only address of both effects. The
  // handler still enters it even when ordinary control only falls through.
  HighStmt Group;
  Group.Kind = StmtKind::Block;
  Group.Addr = 0x1008;
  Group.Body = {assign(0, 1, 1), assign(0, 2, 2)};
  HighFunc F;
  F.Body = {assign(0x1000, 1, 3), Group, result(0x1010, local(1))};
  ASSERT_TRUE(flattenBlocks(F.Body, {0x1008}));
  ASSERT_EQ(F.Body.size(), 5u);
  EXPECT_EQ(F.Body[1].Kind, StmtKind::Block);
  EXPECT_EQ(F.Body[1].Addr, 0x1008u);
  EXPECT_TRUE(F.Body[1].Body.empty());
  F.Body[0] = jump(0x1000, 0x1008);
  EXPECT_EQ(execute(F, 0), std::optional<uint64_t>(1));
}

TEST(HighControlFlowSemantics, AShortTailDoesNotCopyThroughAHandler) {
  for (bool Jump : {false, true})
    for (bool Grouped : {false, true}) {
      SCOPED_TRACE(Jump);
      SCOPED_TRACE(Grouped);
      HighFunc F;
      F.Body = {conditional(0x1000, 0x1020), conditional(0x1004, 0x1020),
                result(0x1008, HighExpr::makeConst(5, 8))};
      HighStmt Group;
      Group.Kind = StmtKind::Block;
      Group.Addr = 0x1020;
      Group.Body = {assign(0x1020, 1, 8), assign(0x1024, 1, 9)};
      if (Grouped)
        F.Body.push_back(Group);
      else
        F.Body.insert(F.Body.end(), Group.Body.begin(), Group.Body.end());
      if (Jump)
        F.Body.push_back(jump(0x1028, 0x1040));
      F.Body.push_back(result(0x1040, local(1)));
      if (Jump)
        duplicateSmallJumpTails(F.Body, {0x1024});
      else
        duplicateSmallReturnTails(F.Body, false, {0x1024});
      EXPECT_EQ(execute(F, 0, true), 5u);
      EXPECT_EQ(execute(F, 1, true), 9u);
      unsigned Copies = 0;
      walkStmts(F.Body, [&](const HighStmt &S) {
        if (S.Kind == StmtKind::Assign && S.Val->Kind == ExprKind::Const &&
            S.Val->ConstVal == 9)
          ++Copies;
      });
      EXPECT_EQ(Copies, 1u);
      if (!Grouped) {
        F.Body.insert(F.Body.begin(), jump(0, 0x1024));
        EXPECT_EQ(execute(F, 0, true), 9u);
      }
    }
}

TEST(HighControlFlowSemantics, AFoldedPadHasAnOrdinaryAndARuntimeEntry) {
  MedFunc M = blockFunction("shared_landing", 4);
  auto C = [](uint64_t V) { return MedVar::makeConst(V, 8); };
  auto IsZero = machineValue(1, Arch::X64);
  IsZero.Size = 1;
  M.Blocks[0].Succs = {2, 1};
  M.Blocks[0].Ops = {
      operation(NdOp::INT_EQUAL, 0x1000, IsZero, {M.Params.front(), C(0)}),
      operation(NdOp::COND_BR, 0x1004, {}, {C(0x1200), IsZero})};
  M.Blocks[1].Preds = {0};
  M.Blocks[1].Ops = {operation(NdOp::CALL, 0x1100, {}, {C(0x2000)}),
                     operation(NdOp::RETURN, 0x1104, {}, {C(5)})};
  M.Blocks[2].Preds = {0};
  M.Blocks[2].Succs = {3};
  M.Blocks[2].Ops = {operation(NdOp::CALL, 0x1200, {}, {C(0x3000)})};
  M.Blocks[3].Preds = {2};
  M.ExceptionMetadata.emplace();
  M.ExceptionMetadata->Itanium.emplace();
  ItaniumCallSite Site;
  Site.GuardedRange = {0x1100, 0x1300};
  Site.LandingPadVA = 0x1300;
  M.ExceptionMetadata->Itanium->CallSites = {Site};
  auto Saved = machineValue(3, Arch::X64);
  M.Blocks[3].Phis = {{Saved, {{1, C(7)}, {2, C(9)}}}};
  M.Blocks[3].Ops = {operation(NdOp::COPY, 0x1300, resultValue(1), {Saved}),
                     operation(NdOp::RETURN, 0x1304, {}, {resultValue(1)})};
  for (int B : {1, 2}) {
    ExceptionalEdge E;
    E.Kind = ExceptionalEdgeKind::ItaniumCatchPad;
    E.TargetVA = 0x1300;
    E.BlockId = 3;
    M.Blocks[B].ExceptionalSuccs = {E};
    E.BlockId = B;
    M.Blocks[3].ExceptionalPreds.push_back(E);
  }
  auto F = MedToHighConverter().convert(M, Arch::X64);
  // Choose the outcome of each call independently of the branch
  // deciding which one to run. A fault skips its ordinary successor.
  for (bool Fault : {false, true}) {
    auto Run = F;
    unsigned Calls = 0;
    walkStmts(Run.Body, [&](HighStmt &S) {
      if (S.Kind != StmtKind::Call)
        return;
      ++Calls;
      if (Fault)
        S = jump(S.Addr, 0x1300);
      else
        S.Kind = StmtKind::Nop;
    });
    EXPECT_EQ(Calls, 2u);
    EXPECT_EQ(execute(Run, 0, true), 9u);
    EXPECT_EQ(execute(Run, 1, true), Fault ? 7u : 5u);
  }
}

TEST(HighControlFlowSemantics, MachineCallReceiptsKeepOneSharedTailOccurrence) {
  // Source evidence authenticates one native occurrence. Mutually exclusive
  // source copies still need a new proof; a tail pass cannot clone a receipt.
  for (unsigned Receipt = 0; Receipt < 11; ++Receipt)
    for (bool Assigned : {false, true})
      for (bool Nested : {false, true})
        for (bool JumpTail : {false, true}) {
          SCOPED_TRACE(Receipt);
          SCOPED_TRACE(Assigned);
          SCOPED_TRACE(Nested);
          SCOPED_TRACE(JumpTail);
          auto Hint = std::make_shared<SourceCallTypeHint>();
          switch (Receipt) {
          case 0:
            Hint->BooleanResult = SourceCallTypeHint::BooleanResultProjection{};
            break;
          case 1:
            Hint->FunctionParameterCall =
                SourceCallTypeHint::FunctionParameterCallEvidence{};
            break;
          case 2:
            Hint->ImmutableNativeCall =
                decltype(Hint->ImmutableNativeCall)::value_type{};
            break;
          case 3:
            Hint->SwiftWitnessFrame =
                decltype(Hint->SwiftWitnessFrame)::value_type{};
            break;
          case 4:
            Hint->Virtual = decltype(Hint->Virtual)::value_type{};
            break;
          case 5:
            Hint->NativeSwiftReceiver =
                decltype(Hint->NativeSwiftReceiver)::value_type{};
            break;
          case 6:
            Hint->SwiftConsumedInput =
                decltype(Hint->SwiftConsumedInput)::value_type{};
            break;
          case 7:
            Hint->SwiftOpaqueValue =
                decltype(Hint->SwiftOpaqueValue)::value_type{};
            break;
          case 10:
            Hint->SwiftValueConstructor =
                decltype(Hint->SwiftValueConstructor)::value_type{};
            break;
          case 9:
            Hint->Signature.Parameters.push_back(
                {"error",
                 NdType::makePtr(NdType::makePtr(NdType::makeVoid()))});
            Hint->Signature.Parameters.back().TheRole =
                SourceParameterTypeHint::Role::SwiftErrorResult;
            break;
          case 8:
            break; // A declaration alone may be copied.
          }
          auto Call = HighExpr::makeCall("callback", 0x2000, {local(0)});
          Call->SourceCallHint = Hint;
          HighStmt Invocation;
          Invocation.Addr = 0x1024;
          if (Assigned) {
            Invocation.Kind = StmtKind::Assign;
            Invocation.Dst = local(1);
            Invocation.Val = Call;
          } else {
            Invocation.Kind = StmtKind::Call;
            Invocation.CallExpr = Call;
          }
          HighStmt Store;
          Store.Kind = StmtKind::Store;
          Store.Addr = 0x1020;
          Store.StoreAddr = HighExpr::makeConst(0x5000, 8);
          Store.StoreVal = local(0);
          std::vector<HighStmt> Tail{Store, Invocation};
          if (Nested) {
            HighStmt Block;
            Block.Kind = StmtKind::Block;
            Block.Addr = 0x1020;
            Block.Body = std::move(Tail);
            Tail = {Block};
          }
          HighFunc F;
          F.Body = {conditional(0x1000, 0x1020), conditional(0x1004, 0x1020),
                    result(0x1008, HighExpr::makeConst(5, 8))};
          F.Body.insert(F.Body.end(), Tail.begin(), Tail.end());
          F.Body.push_back(JumpTail ? jump(0x1028, 0x1040)
                                    : result(0x1028, local(0)));
          if (JumpTail)
            F.Body.push_back(result(0x1040, local(0)));
          if (JumpTail)
            duplicateSmallJumpTails(F.Body);
          else
            duplicateSmallReturnTails(F.Body);
          size_t Evaluations = 0;
          walkStmts(F.Body, [&](const HighStmt &S) {
            forEachExpr(S, [&](const ExprPtr &E) {
              if (E && E->SourceCallHint == Hint)
                ++Evaluations;
            });
          });
          if (Receipt == 8)
            EXPECT_GT(Evaluations, 1U);
          else {
            EXPECT_EQ(Evaluations, 1U);
            EXPECT_GT(countKind(F, StmtKind::Goto), 0U);
          }
        }
}

TEST(HighControlFlowSemantics, NestedExitKeepsOneCallReceiptInSkippedTail) {
  for (bool Bound : {false, true})
    for (bool NestedExpression : {false, true}) {
      SCOPED_TRACE(Bound);
      SCOPED_TRACE(NestedExpression);
      auto Hint = std::make_shared<SourceCallTypeHint>();
      if (Bound)
        Hint->FunctionParameterCall =
            SourceCallTypeHint::FunctionParameterCallEvidence{};
      auto Call = HighExpr::makeCall("callback", 0x2000, {local(0)});
      Call->SourceCallHint = Hint;
      HighStmt Invoke = assign(0x1020, 1, 0);
      Invoke.Val = NestedExpression
                       ? HighExpr::makeBinop(NdOp::INT_ADD, Call,
                                             HighExpr::makeConst(7, 8))
                       : Call;
      HighStmt Early = conditional(0x0ff8, 0x1030);
      HighStmt Inner = conditional(0x1008, 0x1030);
      HighStmt Outer;
      Outer.Kind = StmtKind::If;
      Outer.Addr = 0x1000;
      Outer.Cond = local(0);
      Outer.Body = {Inner, assign(0x1014, 1, 10)};
      HighFunc F;
      F.Body = {assign(0x0ff0, 1, 0), Early, Outer, Invoke,
                result(0x1030, local(1))};
      for (int Round = 0; Round < 4 && reduceSingleUseGotos(F.Body, true);
           ++Round)
        ;
      size_t Evaluations = 0;
      std::function<void(const ExprPtr &)> Count = [&](const ExprPtr &E) {
        if (!E)
          return;
        Evaluations += E->SourceCallHint == Hint;
        E->forEachChildExpr(Count);
      };
      walkStmts(F.Body, [&](const HighStmt &S) { forEachExpr(S, Count); });
      if (Bound)
        EXPECT_EQ(Evaluations, 1U);
      else
        EXPECT_GT(Evaluations, 1U);
    }
}

TEST(HighControlFlowSemantics, ReturnTailCopyKeepsTheOuterLabelOwner) {
  HighFunc F;
  F.Entry = 0x1000;
  F.Name = "nested_label_tail";
  F.ReturnType = NdType::makeInt(8);
  HighStmt Outer;
  Outer.Kind = StmtKind::Block;
  Outer.Addr = 0x1198;
  HighStmt Inner = Outer;
  Inner.Body = {HighStmt{}};
  Inner.Body.front().Kind = StmtKind::Block;
  HighStmt Test;
  Test.Kind = StmtKind::If;
  Test.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(0, 8));
  Test.Body = {assign(0, 1, 5), Inner, jump(0, 0x1300)};
  Outer.Body = {Test, assign(0x1200, 1, 7), jump(0x1204, 0x1300)};
  HighStmt End;
  End.Kind = StmtKind::Block;
  End.Addr = 0x1300;
  F.Body = {conditional(0x1000, 0x1198), Outer, End, result(0x1304, local(1))};
  for (uint64_t Input : {0U, 1U, 7U})
    ASSERT_EQ(execute(F, Input, true), Input ? 7U : 5U);
  duplicateSmallReturnTails(F.Body);
  size_t Entries = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    Entries += S.Kind == StmtKind::Goto && S.GotoTarget == 0x1198;
  });
  EXPECT_EQ(Entries, 1U);
  for (uint64_t Input : {0U, 1U, 7U})
    EXPECT_EQ(execute(F, Input, true), Input ? 7U : 5U);
}

TEST(HighControlFlowSemantics, ReturnTailCopyIncludesTheFirstChildOfItsLabel) {
  HighFunc F;
  F.Entry = 0x1000;
  F.Name = "first_child_tail";
  F.ReturnType = NdType::makeInt(8);
  HighStmt Label;
  Label.Kind = StmtKind::Block;
  Label.Addr = 0x1100;
  Label.Body = {assign(0x1100, 1, 23)};
  F.Body = {jump(0x1000, 0x1100), result(0x1004, HighExpr::makeConst(0, 8)),
            Label, result(0x1104, local(1))};
  ASSERT_EQ(execute(F, 0, true), 23U);
  EXPECT_TRUE(duplicateSmallReturnTails(F.Body));
  EXPECT_EQ(F.Body.front().Kind, StmtKind::Block);
  EXPECT_EQ(execute(F, 0, true), 23U);
}

TEST(HighControlFlowSemantics, JumpTailCopyKeepsTheOuterLabelOwner) {
  HighFunc F;
  F.Entry = 0x1000;
  F.Name = "nested_label_jump_tail";
  F.ReturnType = NdType::makeInt(8);
  HighStmt Outer;
  Outer.Kind = StmtKind::Block;
  Outer.Addr = 0x1198;
  HighStmt Inner = Outer;
  Inner.Body = {assign(0, 1, 41)};
  HighStmt Test;
  Test.Kind = StmtKind::If;
  Test.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(0, 8));
  Test.Body = {assign(0, 1, 5), jump(0, 0x1300), Inner, jump(0, 0x1300)};
  Outer.Body = {Test, assign(0x1200, 1, 7), jump(0x1204, 0x1300)};
  HighStmt End;
  End.Kind = StmtKind::Block;
  End.Addr = 0x1300;
  F.Body = {conditional(0x1000, 0x1198), conditional(0x1004, 0x1198), Outer,
            End, result(0x1304, local(1))};
  for (uint64_t Input : {0U, 1U, 7U})
    ASSERT_EQ(execute(F, Input, true), Input ? 7U : 5U);
  duplicateSmallJumpTails(F.Body);
  size_t Entries = 0;
  walkStmts(F.Body, [&](const HighStmt &S) {
    Entries += S.Kind == StmtKind::Goto && S.GotoTarget == 0x1198;
  });
  EXPECT_EQ(Entries, 2U);
  for (uint64_t Input : {0U, 1U, 7U})
    EXPECT_EQ(execute(F, Input, true), Input ? 7U : 5U);
}

TEST(HighControlFlowDAG, SharedReadMultiplicityDoesNotExpandAsATree) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = 7;
  V.Size = 8;
  ExprPtr Read = HighExpr::makeVar(V);
  ExprPtr Shared = Read;
  for (unsigned I = 0; I != 33; ++I)
    Shared = HighExpr::makeBinop(NdOp::INT_ADD, Shared, Shared);
  HighStmt Assignment;
  Assignment.Kind = StmtKind::Assign;
  Assignment.Addr = 0x1000;
  Assignment.Dst = HighExpr::makeVar(V);
  Assignment.Val = HighExpr::makeConst(1, 8);
  HighStmt RetZero;
  RetZero.Kind = StmtKind::Return;
  RetZero.Addr = 0x1002;
  RetZero.Val = HighExpr::makeConst(0, 8);
  HighStmt Conditional;
  Conditional.Kind = StmtKind::If;
  Conditional.Addr = 0x1001;
  Conditional.Cond = Read;
  Conditional.Body = {RetZero};
  HighStmt RetShared;
  RetShared.Kind = StmtKind::Return;
  RetShared.Addr = 0x1003;
  RetShared.Val = Shared;
  std::vector<HighStmt> Body{Assignment, Conditional, RetShared};
  reduceSingleUseGotos(Body, false);
  ASSERT_FALSE(Body.empty());
  EXPECT_EQ(Body.front().Kind, StmtKind::Assign);
  ASSERT_TRUE(Body.front().Dst);
  EXPECT_EQ(Body.front().Dst->Var, V);
}

namespace {
ExprPtr sharedConstant(unsigned Layers) {
  ExprPtr Value = HighExpr::makeConst(0, 8);
  for (unsigned I = 0; I != Layers; ++I)
    Value = HighExpr::makeBinop(NdOp::INT_ADD, Value, Value);
  return Value;
}
std::vector<HighStmt> conditionalBody(ExprPtr Value, ExprPtr Condition) {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = 17;
  V.Size = 8;
  HighStmt Assign;
  Assign.Kind = StmtKind::Assign;
  Assign.Addr = 0x1000;
  Assign.Dst = HighExpr::makeVar(V);
  Assign.Val = std::move(Value);
  HighStmt Zero;
  Zero.Kind = StmtKind::Return;
  Zero.Addr = 0x1002;
  Zero.Val = HighExpr::makeConst(0, 8);
  HighStmt If;
  If.Kind = StmtKind::If;
  If.Addr = 0x1001;
  If.Cond = std::move(Condition);
  If.Body = {Zero};
  HighStmt One;
  One.Kind = StmtKind::Return;
  One.Addr = 0x1003;
  One.Val = HighExpr::makeConst(1, 8);
  return {Assign, If, One};
}
ExprPtr readVariable() {
  MedVar V;
  V.Kind = MedVar::Temp;
  V.Id = 17;
  V.Size = 8;
  return HighExpr::makeVar(V);
}
bool containsVariable(const std::vector<HighStmt> &Body) {
  std::set<const HighExpr *> Seen;
  bool Found = false;
  auto Visit = [&](auto &&Self, const ExprPtr &E) -> void {
    if (!E || !Seen.insert(E.get()).second)
      return;
    Found |= E->Kind == ExprKind::Var && E->Var.Kind == MedVar::Temp &&
             E->Var.Id == 17;
    E->forEachChildExpr([&](const ExprPtr &Child) { Self(Self, Child); });
  };
  walkStmts(Body, [&](const HighStmt &S) {
    forEachExpr(S, [&](const ExprPtr &E) { Visit(Visit, E); });
  });
  return Found;
}
TEST(HighControlFlowSemantics, ReturnTailFoldReachesAnIndirectCallee) {
  // if (x & 1) { t = v; r = (*(t ? p : q))(); return r; }
  // t = v; r = (*(t ? p : q))(); return r;
  // Both copies of the tail assign t and each reads it once, inside the
  // callee of an indirect call.  The fold counts that read, so it must
  // replace it too: a read left behind would lose its only definition
  // (a64tv_fpcond printed `t14` with no declaration).
  auto Temp = [](int Id, int Ver) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.Id = Id;
    V.SSAVer = Ver;
    V.Size = 8;
    V.TheArch = Arch::X64;
    return HighExpr::makeVar(V, NdType::makeInt(8));
  };
  auto Copy = [&](va_t Address, ExprPtr Dst, ExprPtr Val) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Addr = Address;
    S.Dst = std::move(Dst);
    S.Val = std::move(Val);
    return S;
  };
  auto CallThrough = [&](va_t Address, ExprPtr Dst, ExprPtr Choice) {
    auto Target =
        HighExpr::makeBinop(NdOp::SELECT, std::move(Choice), local(2));
    Target->Operands.push_back(local(3));
    Target->Type = NdType::makeInt(8);
    auto Call = HighExpr::makeCall({}, Address, {});
    Call->IsIndirectCall = true;
    Call->IndirectTarget = std::move(Target);
    Call->Type = NdType::makeInt(8);
    return Copy(Address, std::move(Dst), std::move(Call));
  };
  HighStmt Arm;
  Arm.Kind = StmtKind::If;
  Arm.Addr = 0x1000;
  Arm.Cond =
      HighExpr::makeBinop(NdOp::INT_AND, local(0), HighExpr::makeConst(1, 8));
  Arm.Body = {Copy(0x1004, Temp(7, 1), local(1)),
              CallThrough(0x1008, local(4), Temp(7, 1)),
              result(0x100c, local(4))};
  HighFunc F;
  F.Body = {Arm, Copy(0x1014, Temp(7, 1), local(1)),
            CallThrough(0x1018, local(4), Temp(7, 1)),
            result(0x101c, local(4))};
  foldTempsInReturnTails(F.Body);
  // Whatever the pass folds, no read of t may outlive every assignment of it.
  size_t Assigns = 0, Reads = 0;
  std::function<void(const ExprPtr &)> Count = [&](const ExprPtr &E) {
    if (!E)
      return;
    Reads += E->Kind == ExprKind::Var && E->Var.Kind == MedVar::Temp &&
             E->Var.Id == 7;
    E->forEachChildExpr(Count);
  };
  walkStmts(F.Body, [&](const HighStmt &S) {
    const bool Defines = S.Kind == StmtKind::Assign && S.Dst &&
                         S.Dst->Kind == ExprKind::Var &&
                         S.Dst->Var.Kind == MedVar::Temp && S.Dst->Var.Id == 7;
    Assigns += Defines;
    Count(S.Val);
    Count(S.RetVal);
    Count(S.Cond);
  });
  EXPECT_TRUE(Reads == 0 || Assigns != 0);
}

} // namespace
TEST(HighControlFlowDAG, SubstitutionFindsReadAfterLargeUnrelatedDag) {
  auto Condition =
      HighExpr::makeBinop(NdOp::INT_EQUAL, sharedConstant(33), readVariable());
  auto Body = conditionalBody(HighExpr::makeConst(1, 8), Condition);
  EXPECT_TRUE(reduceSingleUseGotos(Body, false));
  ASSERT_FALSE(Body.empty());
  EXPECT_NE(Body.front().Kind, StmtKind::Assign);
  EXPECT_FALSE(containsVariable(Body));
}
TEST(HighControlFlowDAG, SharedPureRightHandSideKeepsDepthLimit) {
  for (unsigned Layers : {31u, 33u}) {
    SCOPED_TRACE(Layers);
    auto Body = conditionalBody(sharedConstant(Layers), readVariable());
    reduceSingleUseGotos(Body, false);
    ASSERT_FALSE(Body.empty());
    EXPECT_EQ(Body.front().Kind == StmtKind::Assign, Layers == 33);
    EXPECT_EQ(containsVariable(Body), Layers == 33);
  }
}
TEST(HighControlFlowDAG,
     SharedPureNodeAtDifferentDepthsCannotBorrowShallowProof) {
  auto Shared = sharedConstant(29);
  auto Deep =
      HighExpr::makeBinop(NdOp::INT_ADD, Shared, HighExpr::makeConst(0, 8));
  for (unsigned I = 0; I != 3; ++I)
    Deep = HighExpr::makeBinop(NdOp::INT_ADD, Deep, HighExpr::makeConst(0, 8));
  auto Root = HighExpr::makeBinop(NdOp::INT_ADD, Shared, Deep);
  auto Body = conditionalBody(Root, readVariable());
  reduceSingleUseGotos(Body, false);
  ASSERT_FALSE(Body.empty());
  EXPECT_EQ(Body.front().Kind, StmtKind::Assign);
  EXPECT_TRUE(containsVariable(Body));
}

TEST(HighControlFlowDAG, SharedPurePrefixCannotHideAnEffectfulSibling) {
  auto Call = HighExpr::makeCall("effect", 0x2000, {});
  auto Value = HighExpr::makeBinop(NdOp::INT_ADD, sharedConstant(30), Call);
  auto Body = conditionalBody(Value, readVariable());
  reduceSingleUseGotos(Body, false);
  ASSERT_FALSE(Body.empty());
  EXPECT_EQ(Body.front().Kind, StmtKind::Assign);
  EXPECT_EQ(Body.front().Val, Value);
  EXPECT_TRUE(containsVariable(Body));
}

TEST(HighControlFlowSemantics, StoreEntryMayBypassThePrecedingLoad) {
  // On the taken edge the write stores the earlier value of the local.
  // Only the fallthrough path writes back the bytes it read.
  for (bool MemoryDestination : {false, true}) {
    SCOPED_TRACE(MemoryDestination);
    auto Read = assign(0x100c, 1, 0);
    Read.Val = loadSlot();
    auto Write = storeSlot(0x1010, local(1));
    if (MemoryDestination) {
      Write = assign(0x1010, 1, 0);
      Write.Dst = loadSlot();
      Write.Val = local(1);
    }
    HighFunc F;
    F.Body = {storeSlot(0x1000, HighExpr::makeConst(7, 8)),
              assign(0x1004, 1, 29),
              conditional(0x1008, Write.Addr),
              Read,
              Write,
              result(0x1014, loadSlot())};
    ASSERT_EQ(execute(F, 0, true), 7u);
    ASSERT_EQ(execute(F, 1, true), 29u);
    eliminateUnusedValues(F);
    EXPECT_EQ(execute(F, 0, true), 7u);
    EXPECT_EQ(execute(F, 1, true), 29u);
  }
}

TEST(HighControlFlowSemantics, EqualAddressCallsStillExecuteTwice) {
  const auto Address = [] {
    auto E = HighExpr::makeCall("next_address", 0x4000, {});
    E->Type = NdType::makeInt(8);
    return E;
  };
  auto Read = assign(0x1000, 1, 0);
  Read.Val = HighExpr::makeLoad(Address(), NdType::makeInt(8));
  auto Write = storeSlot(0x1004, local(1));
  Write.StoreAddr = Address();
  HighFunc F;
  F.Body = {Read, Write, result(0x1008, local(1))};
  eliminateUnusedValues(F);
  ASSERT_EQ(F.Body.size(), 3u);
  EXPECT_EQ(F.Body[1].Kind, StmtKind::Store);
  EXPECT_EQ(F.Body[1].StoreAddr, Write.StoreAddr);
}

TEST(HighControlFlowSemantics, UninterruptedStoreBackKeepsOnlyTheRead) {
  auto Read = assign(0x1000, 1, 0);
  Read.Val = loadSlot();
  HighFunc F;
  F.Body = {Read, storeSlot(0x1004, local(1)), storeSlot(0x1008, local(1)),
            result(0x100c, local(1))};
  eliminateUnusedValues(F);
  ASSERT_EQ(F.Body.size(), 2u);
  EXPECT_EQ(F.Body.front().Val, Read.Val);
  EXPECT_EQ(F.Body.back().Kind, StmtKind::Return);
}

TEST(HighControlFlowSemantics, StoreEntryCanAlsoBeAnExceptionHandler) {
  HighStmt Try;
  Try.Kind = StmtKind::SEHTry;
  Try.Addr = 0x1000;
  Try.EHRange = {0x1000, 0x1004};
  auto &Clause = Try.EHClauses.emplace_back();
  Clause.Kind = HighEHClauseKind::SEHExcept;
  Clause.HandlerVA = 0x1008;
  auto Read = assign(0x1004, 1, 0);
  Read.Val = loadSlot();
  HighFunc F;
  F.Body = {Try, Read, storeSlot(0x1008, local(1)), result(0x100c, local(1))};
  eliminateUnusedValues(F);
  ASSERT_EQ(F.Body.size(), 4u);
  EXPECT_EQ(F.Body[2].Kind, StmtKind::Store);
}

TEST(HighControlFlowSemantics, NarrowViewDoesNotRestoreTheLoadedWord) {
  auto Read = assign(0x1000, 1, 0);
  Read.Val = loadSlot();
  auto Write = assign(0x1004, 1, 0);
  Write.Dst = loadSlot();
  Write.Val = local(1);
  Write.Val->Type = NdType::makeInt(4);
  HighFunc F;
  F.Body = {Read, Write, result(0x1008, local(1))};
  eliminateUnusedValues(F);
  ASSERT_EQ(F.Body.size(), 3u);
  EXPECT_EQ(F.Body[1].Dst, Write.Dst);
}

TEST(HighControlFlowDAG, StoreBackBoundsSharedAddressComparison) {
  auto Read = assign(0x1000, 1, 0);
  Read.Val = HighExpr::makeLoad(sharedConstant(30), NdType::makeInt(8));
  auto Write = storeSlot(0x1004, local(1));
  Write.StoreAddr = sharedConstant(30);
  HighFunc F;
  F.Body = {Read, Write, result(0x1008, local(1))};
  eliminateUnusedValues(F);
  ASSERT_EQ(F.Body.size(), 3u);
  EXPECT_EQ(F.Body[1].Kind, StmtKind::Store);
}

TEST(HighControlFlowSemantics, PlainAssignmentsInACatchStillNeedLiveness) {
  // No top-level assignment and no complex RHS to classify for effects.
  // Only the second of the two catch-local definitions reaches a read.
  HighFunc F;
  auto &Region = F.Body.emplace_back();
  Region.Kind = StmtKind::CxxTry;
  Region.EHClauses.emplace_back().Kind = HighEHClauseKind::CxxCatch;
  Region.EHClauseBodies.push_back(
      {assign(0x2000, 1, 17), assign(0x2004, 2, 23), result(0x2008, local(2))});
  eliminateUnusedValues(F);
  ASSERT_EQ(F.Body.size(), 1u);
  ASSERT_EQ(F.Body.front().EHClauseBodies.size(), 1u);
  const auto &Handler = F.Body.front().EHClauseBodies.front();
  ASSERT_EQ(Handler.size(), 2u);
  EXPECT_EQ(Handler.front().Kind, StmtKind::Assign);
  EXPECT_EQ(Handler.front().Addr, 0x2004u);
  EXPECT_EQ(Handler.back().Kind, StmtKind::Return);
}

TEST(HighControlFlowSemantics, UnusedValuesKeepPlainReadsAndTheirAddresses) {
  for (bool Nested : {false, true}) {
    SCOPED_TRACE(Nested);
    auto Load = HighExpr::makeLoad(local(0), NdType::makeInt(8, false));
    auto Copy = assign(0x1000, 1, 0);
    Copy.Val = Nested ? HighExpr::makeBinop(NdOp::INT_ADD, Load,
                                            HighExpr::makeConst(3, 8))
                      : Load;
    HighFunc F;
    F.Body = {Copy, result(0x1004, HighExpr::makeConst(7, 8))};
    eliminateUnusedValues(F.Body);
    ASSERT_EQ(F.Body.size(), 2u);
    EXPECT_EQ(F.Body[0].Kind, StmtKind::Assign);
    EXPECT_EQ(F.Body[0].Val, Copy.Val);
    EXPECT_EQ(Load->Operands[0]->Var, local(0)->Var);
  }
}

TEST(HighControlFlowSemantics, SimplifierPublishesSharedReplacementAtEveryUse) {
  for (bool ReverseRoots : {false, true}) {
    SCOPED_TRACE(ReverseRoots);
    auto Shared = HighExpr::makeBinop(NdOp::INT_MULT, local(0),
                                      HighExpr::makeConst(0, 8));
    auto Consumer =
        HighExpr::makeBinop(NdOp::INT_SUB, Shared, HighExpr::makeConst(0, 8));
    auto Copy = assign(0x1000, 1, 0);
    Copy.Val = ReverseRoots ? Consumer : Shared;
    HighFunc F;
    F.Body = {Copy, result(0x1004, ReverseRoots ? Shared : Consumer)};
    ASSERT_TRUE(simplifyAllExprs(F.Body));
    ASSERT_EQ(F.Body[0].Val->Kind, ExprKind::Const);
    EXPECT_EQ(F.Body[0].Val->ConstVal, 0u);
    ASSERT_EQ(F.Body[1].RetVal->Kind, ExprKind::Const);
    EXPECT_EQ(F.Body[1].RetVal->ConstVal, 0u);
    for (uint64_t Input : {uint64_t{0}, uint64_t{1}, ~uint64_t{0}})
      EXPECT_EQ(execute(F, Input), 0u);
    EXPECT_FALSE(simplifyAllExprs(F.Body));
  }
}

TEST(HighControlFlowSemantics, LargeSourceDropsUnobservedBitsButKeepsLoads) {
  for (bool MemoryRead : {false, true}) {
    SCOPED_TRACE(MemoryRead);
    MedFunc F;
    F.Entry = 0x1000;
    F.Name = "large_observed_bytes";
    F.ReturnType = NdType::makeInt(8, false);
    F.Blocks.resize(1);
    auto &B = F.Blocks.front();
    B.Id = 0;
    B.StartAddr = F.Entry;
    auto Temp = [](int Id, uint16_t Bytes) {
      MedVar V;
      V.Kind = MedVar::Temp;
      V.Id = Id;
      V.SSAVer = 1;
      V.Size = Bytes;
      return V;
    };
    // Select the large-function route while leaving the observed calculation
    // small. Dead scalar padding must not change which bytes the return reads.
    for (size_t I = 0; I <= limits::kMaxStructurableMedOps; ++I)
      B.Ops.push_back(operation(NdOp::COPY, F.Entry + B.Ops.size(),
                                Temp(100 + static_cast<int>(I), 8),
                                {MedVar::makeConst(I, 8)}));
    MedVar Byte = MedVar::makeUnspecified(1, Arch::X64);
    if (MemoryRead) {
      Byte = Temp(1, 1);
      B.Ops.push_back(operation(NdOp::LOAD, F.Entry + B.Ops.size(), Byte,
                                {MedVar::makeConst(0x8000, 8)}));
    }
    const auto Wide = Temp(2, 8), Shifted = Temp(3, 8), Answer = Temp(4, 8);
    B.Ops.push_back(
        operation(NdOp::INT_ZEXT, F.Entry + B.Ops.size(), Wide, {Byte}));
    B.Ops.push_back(operation(NdOp::INT_RIGHT, F.Entry + B.Ops.size(), Shifted,
                              {Wide, MedVar::makeConst(8, 8)}));
    B.Ops.push_back(operation(NdOp::INT_OR, F.Entry + B.Ops.size(), Answer,
                              {Shifted, MedVar::makeConst(7, 8)}));
    B.Ops.push_back(
        operation(NdOp::RETURN, F.Entry + B.Ops.size(), {}, {Answer}));
    B.EndAddr = F.Entry + B.Ops.size();
    auto High = MedToHighConverter().convert(F, Arch::X64);
    unsigned Loads = 0;
    walkStmts(High.Body, [&](const HighStmt &S) {
      forEachExpr(S, [&](const ExprPtr &Root) {
        auto Visit = [&](auto &&Self, const ExprPtr &E) -> void {
          if (!E)
            return;
          Loads += E->Kind == ExprKind::Load;
          E->forEachChildExpr([&](const ExprPtr &Child) { Self(Self, Child); });
        };
        Visit(Visit, Root);
      });
    });
    EXPECT_EQ(Loads != 0, MemoryRead);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::COFF;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    ASSERT_TRUE(HighCEmitter().emit({High}, Out, Options));
    EXPECT_EQ(Text.find("unknown value"), std::string::npos) << Text;
    if (!MemoryRead)
      EXPECT_EQ(execute(High, 0, true), 7u);
  }
}

TEST(HighControlFlowSemantics, LargeSourceNamesDeepConditionalValues) {
  auto Work = [&] {
    MedFunc F;
    F.Entry = 0x1000;
    F.Name = "large_conditional_values";
    F.ReturnType = NdType::makeInt(8, false);
    F.CC = CallingConv::Win64;
    MedVar Input;
    Input.Kind = MedVar::Param;
    Input.Id = 0;
    Input.Size = 8;
    Input.RegOff = getTargetRegInfo(Arch::X64)
                       .integerArgumentLayout(BinaryFormat::COFF)
                       .Registers.front();
    Input.TheArch = Arch::X64;
    F.Params.push_back(Input);
    // A reachable chain selects the large-CFG path without a large arithmetic
    // workload. Its final value must survive the same presentation as a small
    // function, rather than reaching the C writer's recursion placeholder.
    F.Blocks.resize(limits::kMaxStructurableMedBlocks + 1);
    for (unsigned I = 0; I < F.Blocks.size(); ++I) {
      auto &B = F.Blocks[I];
      B.Id = I;
      B.StartAddr = F.Entry + I * 0x10;
      B.EndAddr = B.StartAddr + 0x10;
      if (I)
        B.Preds.push_back(I - 1);
      if (I + 1 < F.Blocks.size()) {
        B.Succs.push_back(I + 1);
        B.Ops.push_back(operation(NdOp::BRANCH, B.StartAddr, {},
                                  {MedVar::makeConst(B.StartAddr + 0x10, 8)}));
      }
    }
    auto &B = F.Blocks.back();
    auto Temp = [](int Id, uint16_t Bytes) {
      MedVar V;
      V.Kind = MedVar::Temp;
      V.Id = Id;
      V.SSAVer = 1;
      V.Size = Bytes;
      V.TheArch = Arch::X64;
      return V;
    };
    MedVar Value = MedVar::makeConst(0, 8);
    for (unsigned I = 0; I < 300; ++I) {
      const auto Condition = Temp(1 + 3 * I, 1);
      const auto Choice = Temp(2 + 3 * I, 8);
      const auto Masked = Temp(3 + 3 * I, 8);
      B.Ops.push_back(operation(NdOp::INT_EQUAL, B.StartAddr + B.Ops.size(),
                                Condition, {Input, MedVar::makeConst(I, 8)}));
      B.Ops.push_back(operation(NdOp::SELECT, B.StartAddr + B.Ops.size(),
                                Choice,
                                {Condition, MedVar::makeConst(I, 8), Value}));
      B.Ops.push_back(operation(NdOp::INT_AND, B.StartAddr + B.Ops.size(),
                                Masked, {Choice, MedVar::makeConst(3, 8)}));
      Value = Masked;
    }
    B.Ops.push_back(
        operation(NdOp::RETURN, B.StartAddr + B.Ops.size(), {}, {Value}));
    B.EndAddr = B.StartAddr + B.Ops.size();
    auto High = MedToHighConverter().convert(F, Arch::X64);
    CEmitterOptions Options;
    Options.TheArch = Arch::X64;
    Options.Format = BinaryFormat::COFF;
    std::string Text;
    llvm::raw_string_ostream Out(Text);
    ASSERT_TRUE(HighCEmitter().emit({High}, Out, Options));
    EXPECT_EQ(Text.find("truncated:"), std::string::npos);
    EXPECT_EQ(Text.find("unknown value"), std::string::npos);
    for (uint64_t Value : {0u, 1u, 17u, 127u, 298u, 299u, 300u, 999u})
      EXPECT_EQ(execute(High, Value, true), Value < 300 ? Value & 3 : 0);
  };
  runWithLargeStackThreads(1, Work);
}

TEST(HighControlFlowSemantics, ConsecutiveExternalSkipsKeepEachPathValue) {
  HighFunc F;
  F.Entry = 0x1000;
  F.ReturnType = NdType::makeInt(8);
  F.Body.push_back(assign(F.Entry, 1, 0));
  for (unsigned I = 0; I != 8; ++I) {
    const va_t Address = 0x1100 + I * 0x100;
    const uint64_t Bit = uint64_t{1} << I;
    auto Choice = conditional(Address, Address + 0x80);
    Choice.Cond = HighExpr::makeBinop(NdOp::INT_AND, local(0),
                                      HighExpr::makeConst(Bit, 8));
    auto Add = [&](va_t At, uint64_t Value) {
      auto S = assign(At, 1, 0);
      S.Val = HighExpr::makeBinop(NdOp::INT_ADD, local(1),
                                  HighExpr::makeConst(Value, 8));
      return S;
    };
    F.Body.push_back(std::move(Choice));
    F.Body.push_back(Add(Address + 0x10, Bit));
    F.Body.push_back(jump(Address + 0x14, Address + 0x100));
    F.Body.push_back(Add(Address + 0x80, 2 * Bit));
    F.Body.push_back(jump(Address + 0x84, Address + 0x100));
  }
  F.Body.push_back(result(0x1900, local(1)));
  for (uint64_t Input = 0; Input != 256; ++Input)
    ASSERT_EQ(execute(F, Input, true), 255 + Input);

  invertSkipGotos(F);
  for (uint64_t Input = 0; Input != 256; ++Input)
    EXPECT_EQ(execute(F, Input, true), 255 + Input);
}

TEST(HighControlFlowSemantics, ExternalSkipsKeepEarlierNestedIncomingEdges) {
  HighFunc F;
  F.Entry = 0x1000;
  F.ReturnType = NdType::makeInt(8);
  auto First = conditional(0x1004, 0x1040);
  First.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(1, 8));
  auto Inner = conditional(0x1010, 0x1060);
  Inner.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(2, 8));
  auto Second = conditional(0x1040, 0x1080);
  Second.Cond =
      HighExpr::makeBinop(NdOp::INT_EQUAL, local(0), HighExpr::makeConst(1, 8));
  auto Shared = assign(0x1060, 1, 0);
  Shared.Val =
      HighExpr::makeBinop(NdOp::INT_ADD, local(1), HighExpr::makeConst(7, 8));
  F.Body = {assign(0x1000, 1, 0),
            First,
            Inner,
            assign(0x1014, 1, 3),
            jump(0x1018, 0x1040),
            Second,
            assign(0x1050, 1, 5),
            Shared,
            jump(0x1064, 0x1090),
            result(0x1080, local(1)),
            result(0x1090, local(1))};
  ASSERT_EQ(execute(F, 0, true), 12u);
  ASSERT_EQ(execute(F, 1, true), 0u);
  ASSERT_EQ(execute(F, 2, true), 7u);
  invertSkipGotos(F);
  EXPECT_EQ(execute(F, 0, true), 12u);
  EXPECT_EQ(execute(F, 1, true), 0u);
  EXPECT_EQ(execute(F, 2, true), 7u);
}

TEST(HighControlFlowSemantics, UnusedValuesDropReadsOfTheirOwnFrame) {
  MedVar Entry;
  Entry.Kind = MedVar::Reg;
  Entry.Id = 40;
  Entry.Size = 8;
  Entry.RegOff = getTargetRegInfo(Arch::X64).StackPointer;
  Entry.TheArch = Arch::X64;
  const auto Below = [](ExprPtr Base, uint64_t Bytes) {
    return HighExpr::makeBinop(NdOp::INT_SUB, std::move(Base),
                               HighExpr::makeConst(Bytes, 8));
  };
  const auto Named = [](int Id) {
    auto Value = local(Id);
    Value->Var.TheArch = Arch::X64;
    return Value;
  };
  const auto Read = [&](va_t Address, int Id, ExprPtr From) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Addr = Address;
    S.Dst = Named(Id);
    S.Val = HighExpr::makeLoad(std::move(From), NdType::makeInt(8, false));
    return S;
  };
  HighFunc F;
  F.FrameSize = 256;
  // More stack adjustments than one recursive address walk may follow.
  ExprPtr Moved = HighExpr::makeVar(Entry);
  for (int I = 0; I != 40; ++I) {
    HighStmt Adjust;
    Adjust.Kind = StmtKind::Assign;
    Adjust.Addr = 0x1000 + I;
    Adjust.Dst = Named(100 + I);
    Adjust.Val = Below(std::move(Moved), 4);
    F.Body.push_back(std::move(Adjust));
    Moved = Named(100 + I);
  }
  F.Body.push_back(Read(0x2000, 1, Below(HighExpr::makeVar(Entry), 8)));
  F.Body.push_back(Read(0x2004, 2, Moved));
  // Past the frame, and through a pointer, a read can fault.
  F.Body.push_back(Read(0x2008, 3, Below(HighExpr::makeVar(Entry), 512)));
  F.Body.push_back(Read(0x200C, 4, local(0)));
  F.Body.push_back(result(0x2010, HighExpr::makeConst(7, 8)));
  eliminateUnusedValues(F);
  ASSERT_EQ(F.Body.size(), 3u);
  EXPECT_EQ(F.Body[0].Dst->Var.Id, 3);
  EXPECT_EQ(F.Body[1].Dst->Var.Id, 4);
  EXPECT_EQ(F.Body[2].Kind, StmtKind::Return);
}

TEST(HighControlFlowSemantics, UnusedOwnFrameReadsFollowEveryStackAdjustment) {
  // An unused reload that stays read keeps the save of its register alive.
  // Whether it is a read of the function's own frame cannot depend on how the
  // machine spelled the adjustment or on the function's other locals.
  const auto EntryOf = [](Arch Target, uint16_t Bytes) {
    MedVar Entry;
    Entry.Kind = MedVar::Reg;
    Entry.Id = 40;
    Entry.Size = Bytes;
    Entry.RegOff = getTargetRegInfo(Target).StackPointer;
    Entry.TheArch = Target;
    return Entry;
  };
  const auto Temporary = [](int Id, uint16_t Bytes) {
    MedVar Var;
    Var.Kind = MedVar::Temp;
    Var.Id = Id;
    Var.Size = Bytes;
    return HighExpr::makeVar(Var, NdType::makeInt(Bytes, false));
  };
  const auto Assign = [](va_t Address, ExprPtr Destination, ExprPtr Value) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Addr = Address;
    S.Dst = std::move(Destination);
    S.Val = std::move(Value);
    return S;
  };
  const auto Adjusted = [](ExprPtr Base, uint64_t Bits, uint16_t Bytes) {
    auto Sum = HighExpr::makeBinop(NdOp::INT_ADD, std::move(Base),
                                   HighExpr::makeConst(Bits, Bytes));
    Sum->Type = NdType::makeInt(Bytes, false);
    return Sum;
  };
  const auto Remaining = [&](Arch Target, uint16_t Bytes, uint64_t Bits) {
    HighFunc F;
    F.FrameSize = 64;
    F.Body.push_back(
        Assign(0x1000, Temporary(1, Bytes),
               Adjusted(HighExpr::makeVar(EntryOf(Target, Bytes),
                                          NdType::makeInt(Bytes, false)),
                        Bits, Bytes)));
    F.Body.push_back(Assign(0x1004, Temporary(2, Bytes),
                            HighExpr::makeLoad(Temporary(1, Bytes),
                                               NdType::makeInt(Bytes, false))));
    F.Body.push_back(result(0x1008, HighExpr::makeConst(7, Bytes)));
    eliminateUnusedValues(F);
    return F.Body.size();
  };
  // i386's `add esp, -12` carries the displacement sign-extended.
  EXPECT_EQ(Remaining(Arch::X86, 4, UINT64_C(0xFFFFFFFFFFFFFFF4)), 1u);
  EXPECT_EQ(Remaining(Arch::X86, 4, UINT64_C(0xFFFFFFF4)), 1u);
  // High bits that extend nothing are no displacement, and the read stays.
  EXPECT_EQ(Remaining(Arch::X86, 4, UINT64_C(0x1FFFFFFF4)), 3u);
  // An AArch64 funclet's locals are all temporaries: only its stack pointer
  // names the target.
  EXPECT_EQ(Remaining(Arch::AArch64, 8, UINT64_C(0xFFFFFFFFFFFFFFF0)), 1u);
}

TEST(HighControlFlowSemantics, RepeatedSplicesKeepMovedNestedEntriesCurrent) {
  // Each case first moves a container, then the block reached from inside
  // that container. These edits grow destination vectors, leave holes in the
  // source, and destroy the original nested lists. The next collection must
  // find the moved jump in its new parent and retain every pinned entry.
  for (StmtKind Kind : {StmtKind::Block, StmtKind::IfElse, StmtKind::Switch})
    for (bool PinEntries : {false, true}) {
      SCOPED_TRACE(static_cast<int>(Kind));
      SCOPED_TRACE(PinEntries);
      HighStmt Dispatch;
      Dispatch.Kind = StmtKind::Switch;
      Dispatch.Addr = 0x1000;
      Dispatch.SwitchExpr = local(0);
      HighFunc F;
      std::set<va_t> Pinned;
      for (unsigned I = 0; I != 32; ++I) {
        const va_t Entry = 0x2000 + 0x100 * I;
        const va_t Target = Entry + 0x40;
        SwitchCase Case;
        Case.Value = I;
        Case.Body = {assign(0, 1, 9), jump(0, Entry)};
        Dispatch.Cases.push_back(std::move(Case));

        HighStmt Container;
        Container.Kind = Kind;
        Container.Addr = Entry;
        std::vector<HighStmt> Body;
        for (unsigned J = 0; J != 12; ++J)
          Body.push_back(assign(0, 2, J));
        Body.push_back(jump(0, Target));
        if (Kind == StmtKind::Switch) {
          Container.SwitchExpr = HighExpr::makeConst(0, 8);
          SwitchCase Inner;
          Inner.Value = 0;
          Inner.Body = std::move(Body);
          Container.Cases.push_back(std::move(Inner));
          Container.DefaultBody = {result(0, HighExpr::makeConst(9998, 8))};
        } else {
          Container.Body = std::move(Body);
          if (Kind == StmtKind::IfElse) {
            Container.Cond = HighExpr::makeConst(1, 8);
            Container.ElseBody = {result(0, HighExpr::makeConst(9999, 8))};
          }
        }
        F.Body.push_back(std::move(Container));
        F.Body.push_back(result(Entry + 4, HighExpr::makeConst(9996, 8)));
        F.Body.push_back(
            storeSlot(Target, HighExpr::makeConst(1000 + 7 * I, 8)));
        F.Body.push_back(result(Target + 4, loadSlot()));
        if (PinEntries && I % 8 == 0)
          Pinned.insert(Target);
      }
      F.Body.insert(F.Body.begin(),
                    result(0x1004, HighExpr::makeConst(9997, 8)));
      F.Body.insert(F.Body.begin(), std::move(Dispatch));
      auto CheckResults = [&] {
        for (uint64_t I = 0; I != 33; ++I)
          EXPECT_EQ(execute(F, I, true), I < 32 ? 1000 + 7 * I : 9997);
      };
      CheckResults();
      for (unsigned Round = 0; Round != 3; ++Round) {
        SCOPED_TRACE(Round);
        reduceSingleUseGotos(F.Body, /*SpliceRegions=*/true, Pinned);
        CheckResults();
      }
      EXPECT_EQ(countKind(F, StmtKind::Store), 32u);
      EXPECT_EQ(countKind(F, StmtKind::Goto), Pinned.size());
    }
}

TEST(HighControlFlowSemantics,
     SpliceRebuildsKeepNewFallthroughEntriesAndUnchangedLists) {
  HighFunc F;
  F.Entry = 0x1000;
  HighStmt Dispatch;
  Dispatch.Kind = StmtKind::Switch;
  Dispatch.Addr = F.Entry;
  Dispatch.SwitchExpr = local(0);
  HighStmt Unchanged;
  Unchanged.Kind = StmtKind::Block;
  Unchanged.Addr = 0x1800;
  for (unsigned I = 0; I != 96; ++I)
    Unchanged.Body.push_back(assign(0, 2, I));
  Unchanged.Body.push_back(result(0, HighExpr::makeConst(9997, 8)));
  F.Body.push_back(std::move(Unchanged));
  for (unsigned I = 0; I != 8; ++I) {
    const va_t Entry = 0x3000 + 0x100 * I;
    SwitchCase Case;
    Case.Value = I;
    Case.Body = {jump(0, Entry)};
    Dispatch.Cases.push_back(std::move(Case));
    HighStmt Source;
    Source.Kind = StmtKind::Block;
    Source.Addr = Entry - 8;
    Source.Body.push_back(result(0, HighExpr::makeConst(9996, 8)));
    Source.Body.push_back(assign(Entry, 2, 0));
    for (unsigned J = 0; J != 12; ++J)
      Source.Body.push_back(assign(0, 2, J));
    Source.Body.push_back(storeSlot(0, HighExpr::makeConst(1000 + 7 * I, 8)));
    F.Body.push_back(std::move(Source));
    F.Body.push_back(result(Entry + 0x80, loadSlot()));
  }
  F.Body.insert(F.Body.begin(), std::move(Dispatch));
  auto Check = [&] {
    // The independent executor resolves top-level labels. Linearize only
    // these unconditional fixture blocks, retaining their entry addresses.
    auto Linear = F;
    Linear.Body.clear();
    std::function<void(const std::vector<HighStmt> &)> Append =
        [&](const std::vector<HighStmt> &Body) {
          for (const auto &S : Body) {
            if (S.Kind == StmtKind::Block) {
              HighStmt Anchor;
              Anchor.Kind = StmtKind::Nop;
              Anchor.Addr = S.Addr;
              Linear.Body.push_back(std::move(Anchor));
              Append(S.Body);
            } else {
              Linear.Body.push_back(S);
            }
          }
        };
    Append(F.Body);
    for (uint64_t I = 0; I != 10; ++I)
      EXPECT_EQ(execute(Linear, I, true), I < 8 ? 1000 + 7 * I : 9997);
  };
  Check();
  for (unsigned Round = 0; Round != 3; ++Round) {
    reduceSingleUseGotos(F.Body, true, {});
    Check();
    ASSERT_EQ(F.Body.front().Kind, StmtKind::Switch);
    for (const auto &Case : F.Body.front().Cases)
      EXPECT_TRUE(std::any_of(
          Case.Body.begin(), Case.Body.end(),
          [](const HighStmt &S) { return S.Kind == StmtKind::Store; }));
    EXPECT_EQ(countKind(F, StmtKind::Store), 8u);
  }
}

TEST(HighControlFlowSemantics, SyntheticHighAddressReturnsKeepBothPaths) {
  // Continuation bridges use the last valid addresses for their entry and
  // return blocks. These are real labels, even in a hash table with sentinels.
  for (const va_t Base :
       {va_t(1), va_t(0x1000), InvalidVA - 0x100, InvalidVA - 3})
    for (const bool Reverse : {false, true}) {
      SCOPED_TRACE(Base);
      SCOPED_TRACE(Reverse);
      const auto Taken = Base + (Reverse ? 1 : 2);
      const auto Fallthrough = Base + (Reverse ? 2 : 1);
      HighFunc F;
      F.Entry = Base;
      F.Body = {conditional(Base, Taken),
                result(Fallthrough, HighExpr::makeConst(7, 8)),
                result(Taken, HighExpr::makeConst(42, 8))};
      // The branch's synthetic goto has no separate machine instruction.
      F.Body.front().Body.front().Addr = 0;
      for (const uint64_t Choice : {0, 1})
        ASSERT_EQ(execute(F, Choice, true), Choice ? 42u : 7u);
      structureIfElse(F, 10);
      for (const uint64_t Choice : {0, 1})
        EXPECT_EQ(execute(F, Choice, true), Choice ? 42u : 7u);
    }
}

TEST(HighControlFlowSemantics, StatementIndexRetainsSyntheticReturnLabels) {
  AddrMap Index;
  Index.rebuild({conditional(InvalidVA - 3, InvalidVA - 1),
                 result(InvalidVA - 2, HighExpr::makeConst(7, 8)),
                 result(InvalidVA - 1, HighExpr::makeConst(42, 8))});
  Index.ensureSorted();
  const std::vector<std::pair<va_t, size_t>> Labels{
      {InvalidVA - 3, 0}, {InvalidVA - 2, 1}, {InvalidVA - 1, 2}};
  EXPECT_EQ(Index.Sorted, Labels);
}

TEST(HighControlFlowSemantics, WordIdentitiesReadThroughSSALocals) {
  // t = x & c, read twice, the way a register an instruction doubles in
  // place (add r, r) or two identities share is: (x ^ c) + (t + t) is
  // x + c, and ((x | c) + t) * ((x ^ c) + t * 2) is (x + c) * (x + c).
  // A second write of t or of a leaf, t's address, a phi copy of t, or no
  // SSA reading at all keeps t.
  enum Form {
    Doubled,
    Shared,
    WrittenTwice,
    LeafWrittenTwice,
    Addressed,
    PhiCopy,
    NoReading
  };
  for (const Form Shape : {Doubled, Shared, WrittenTwice, LeafWrittenTwice,
                           Addressed, PhiCopy, NoReading}) {
    SCOPED_TRACE(int(Shape));
    const auto Word = NdType::makeInt(8, false);
    const auto Typed = [&](ExprPtr V) {
      V->Type = Word;
      return V;
    };
    const auto Binary = [&](NdOp Op, ExprPtr L, ExprPtr R) {
      return Typed(HighExpr::makeBinop(Op, std::move(L), std::move(R)));
    };
    ExprPtr X = Typed(local(0));
    ExprPtr C = Typed(HighExpr::makeConst(0xA5, 8));
    if (Shape == LeafWrittenTwice)
      C = Typed(local(3));
    const auto T = [&] { return Typed(local(2)); };
    HighFunc F;
    if (Shape == LeafWrittenTwice)
      for (const uint64_t Value : {0x5Au, 0xA5u})
        F.Body.push_back(assign(0x8, 3, Value));
    HighStmt Define = setLocal(0x10, 2, Binary(NdOp::INT_AND, X, C));
    Define.Dst->Type = Word;
    Define.IsPhiCopy = Shape == PhiCopy;
    F.Body.push_back(Define);
    if (Shape == WrittenTwice)
      F.Body.push_back(Define);
    if (Shape == Addressed) {
      HighStmt Escape;
      Escape.Kind = StmtKind::ExprStmt;
      Escape.Addr = 0x18;
      auto Address = std::make_shared<HighExpr>();
      Address->Kind = ExprKind::Addr;
      Address->Type = NdType::makePtr();
      Address->Operands = {T()};
      Escape.Val = HighExpr::makeCall("keep", 0x4000, {Address});
      F.Body.push_back(Escape);
    }
    const ExprPtr Sum = Binary(NdOp::INT_XOR, X, C);
    ExprPtr Root =
        Shape == Shared
            ? Binary(NdOp::INT_MULT,
                     Binary(NdOp::INT_ADD, Binary(NdOp::INT_OR, X, C), T()),
                     Binary(NdOp::INT_ADD, Sum,
                            Binary(NdOp::INT_MULT, T(),
                                   Typed(HighExpr::makeConst(2, 8)))))
            : Binary(NdOp::INT_ADD, Sum, Binary(NdOp::INT_ADD, T(), T()));
    F.Body.push_back(result(0x20, Root));
    simplifyAllExprs(F.Body);
    if (Shape != NoReading)
      foldWordIdentities(F.Body, HighSSAWords(F.Body));
    // Whether the returned value still reads t.
    bool ReadsT = false;
    std::vector<ExprPtr> Work{F.Body.back().RetVal};
    while (!Work.empty()) {
      const ExprPtr E = Work.back();
      Work.pop_back();
      if (!E)
        continue;
      ReadsT |= E->Kind == ExprKind::Var && E->Var.Id == 2;
      Work.insert(Work.end(), E->Operands.begin(), E->Operands.end());
    }
    EXPECT_EQ(ReadsT, Shape != Doubled && Shape != Shared)
        << F.Body.back().RetVal->str();
    if (Shape != Doubled && Shape != Shared)
      continue;
    EXPECT_EQ(F.Body.back().RetVal->Op,
              Shape == Shared ? NdOp::INT_MULT : NdOp::INT_ADD);
    for (uint64_t Input = 0; Input < 256; ++Input) {
      const uint64_t XValue = Input * UINT64_C(0x0101010101010101);
      const uint64_t Expected =
          Shape == Shared ? (XValue + 0xA5) * (XValue + 0xA5) : XValue + 0xA5;
      ASSERT_EQ(execute(F, XValue), Expected);
    }
  }
}

TEST(HighControlFlowSemantics, WordIdentitiesReadExtendedPairsThroughLocals) {
  // A 32-bit AND an x86-64 register holds zero-extended, t = (u64)(x & c),
  // read at 32 bits: (u32)t + (x | c), and (u32)((u64)(x ^ c) + t * 2) as
  // `lea edx, [rcx + rax*2]` sums at 64 bits. Both are x + c at 32 bits.
  for (const bool Lea : {false, true}) {
    SCOPED_TRACE(Lea);
    const auto Word = NdType::makeInt(4, false);
    const auto Wide = NdType::makeInt(8, false);
    const auto As = [](const TypeRef &Type, ExprPtr V) {
      V->Type = Type;
      return V;
    };
    ExprPtr X = local(0);
    X->Var.Size = 4;
    X->Type = Word;
    const ExprPtr C = As(Word, HighExpr::makeConst(0xA5, 4));
    const ExprPtr Both = As(Word, HighExpr::makeBinop(NdOp::INT_AND, X, C));
    HighStmt Define =
        setLocal(0x10, 2, As(Wide, HighExpr::makeUnary(NdOp::INT_ZEXT, Both)));
    Define.Dst->Type = Wide;
    const auto T = [&] { return As(Wide, local(2)); };
    const auto Low = [&](ExprPtr V) {
      auto Cast = std::make_shared<HighExpr>();
      Cast->Kind = ExprKind::Cast;
      Cast->Type = Cast->CastTo = Word;
      Cast->Operands = {std::move(V)};
      return Cast;
    };
    ExprPtr Root;
    if (Lea) {
      const ExprPtr Sum =
          As(Wide, HighExpr::makeUnary(
                       NdOp::INT_ZEXT,
                       As(Word, HighExpr::makeBinop(NdOp::INT_XOR, X, C))));
      const ExprPtr Carries =
          As(Wide, HighExpr::makeBinop(NdOp::INT_MULT, T(),
                                       As(Wide, HighExpr::makeConst(2, 8))));
      Root = Low(As(Wide, HighExpr::makeBinop(NdOp::INT_ADD, Sum, Carries)));
    } else {
      Root = As(Word, HighExpr::makeBinop(
                          NdOp::INT_ADD, Low(T()),
                          As(Word, HighExpr::makeBinop(NdOp::INT_OR, X, C))));
    }
    HighFunc F;
    F.Body = {Define, result(0x20, Root)};
    simplifyAllExprs(F.Body);
    foldWordIdentities(F.Body, HighSSAWords(F.Body));
    const ExprPtr &Folded = F.Body.back().RetVal;
    ASSERT_EQ(Folded->Kind, ExprKind::BinOp) << Folded->str();
    EXPECT_EQ(Folded->Op, NdOp::INT_ADD) << Folded->str();
    for (const ExprPtr &Operand : Folded->Operands)
      EXPECT_TRUE(Operand->Kind == ExprKind::Const ||
                  (Operand->Kind == ExprKind::Var && Operand->Var.Id == 0))
          << Folded->str();
    for (uint64_t Input = 0; Input < 256; ++Input) {
      const uint64_t XValue = Input * UINT64_C(0x01010101);
      const auto Value = execute(F, XValue);
      ASSERT_TRUE(Value.has_value());
      EXPECT_EQ(*Value & 0xFFFFFFFFu, (XValue + 0xA5) & 0xFFFFFFFFu);
    }
  }
}

TEST(HighControlFlowSemantics, TestsOfOneFloatingPairMergeIntoOneComparison) {
  // UCOMISD's flags are the orderings they hold for: CF less or unordered,
  // ZF equal or unordered, PF unordered. `ja` (!CF && !ZF) is `a > b`, `jae`
  // (!CF) is `a >= b`, `je` past `jp` (ZF && !PF) is `a == b`, and `jne` or
  // `jp` (!ZF || PF) is `a != b`. Each folds to one comparison that holds for
  // the same orderings, NaN included; a value compared with itself, a NaN
  // test. Tests of another pair stay apart.
  auto floating = [](int Id) {
    MedVar V;
    V.Kind = MedVar::Temp;
    V.Id = Id;
    V.Size = 8;
    auto E = HighExpr::makeVar(V);
    E->Type = NdType::makeFloat(8);
    return E;
  };
  auto truth = [](ExprPtr E) {
    E->Type = NdType::makeInt(1, false);
    return E;
  };
  auto both = [&](NdOp Op, ExprPtr A, ExprPtr B) {
    return truth(HighExpr::makeBinop(Op, std::move(A), std::move(B)));
  };
  auto one = [&](NdOp Op, ExprPtr A) {
    return truth(HighExpr::makeUnary(Op, std::move(A)));
  };
  // The flags of comparing Left with Right, as the lifter's reading of
  // UCOMISD writes them.
  struct Flags {
    ExprPtr Carry, Zero, Parity;
  };
  auto flags = [&](int Left, int Right) {
    return Flags{
        one(NdOp::BOOL_NOT,
            both(NdOp::FLOAT_LESSEQUAL, floating(Right), floating(Left))),
        one(NdOp::BOOL_NOT,
            both(NdOp::BOOL_OR,
                 both(NdOp::FLOAT_LESS, floating(Left), floating(Right)),
                 both(NdOp::FLOAT_LESS, floating(Right), floating(Left)))),
        both(NdOp::BOOL_OR, one(NdOp::FLOAT_ISNAN, floating(Left)),
             one(NdOp::FLOAT_ISNAN, floating(Right)))};
  };
  std::function<bool(const ExprPtr &, double, double, double)> holds =
      [&](const ExprPtr &E, double A, double B, double C) -> bool {
    const auto Number = [&](const ExprPtr &X) {
      if (X->Kind == ExprKind::Const) {
        double Value;
        std::memcpy(&Value, &X->ConstVal, sizeof Value);
        return Value;
      }
      EXPECT_EQ(X->Kind, ExprKind::Var) << X->str();
      return X->Var.Id == 0 ? A : X->Var.Id == 1 ? B : C;
    };
    if (E->Kind == ExprKind::Const)
      return E->ConstVal != 0;
    if (E->Kind == ExprKind::Cast)
      return holds(E->Operands[0], A, B, C);
    switch (E->Op) {
    case NdOp::BOOL_NOT:
      return !holds(E->Operands[0], A, B, C);
    case NdOp::INT_ZEXT:
      return holds(E->Operands[0], A, B, C);
    case NdOp::BOOL_AND:
    case NdOp::INT_AND:
      return holds(E->Operands[0], A, B, C) && holds(E->Operands[1], A, B, C);
    case NdOp::BOOL_OR:
    case NdOp::INT_OR:
      return holds(E->Operands[0], A, B, C) || holds(E->Operands[1], A, B, C);
    case NdOp::INT_EQUAL:
      return holds(E->Operands[0], A, B, C) == holds(E->Operands[1], A, B, C);
    case NdOp::INT_NOTEQUAL:
    case NdOp::BOOL_XOR:
    case NdOp::INT_XOR:
      return holds(E->Operands[0], A, B, C) != holds(E->Operands[1], A, B, C);
    case NdOp::FLOAT_ISNAN:
      return std::isnan(Number(E->Operands[0]));
    case NdOp::FLOAT_LESS:
      return Number(E->Operands[0]) < Number(E->Operands[1]);
    case NdOp::FLOAT_LESSEQUAL:
      return Number(E->Operands[0]) <= Number(E->Operands[1]);
    case NdOp::FLOAT_EQUAL:
      return Number(E->Operands[0]) == Number(E->Operands[1]);
    case NdOp::FLOAT_NOTEQUAL:
      return Number(E->Operands[0]) != Number(E->Operands[1]);
    default:
      ADD_FAILURE() << E->str();
      return false;
    }
  };
  const double NaN = std::numeric_limits<double>::quiet_NaN();
  const std::vector<std::array<double, 3>> Orderings{
      {1, 2, 3},   {2, 1, 3},     {1, 1, 3},      {NaN, 1, 3}, {1, NaN, 3},
      {1, 2, NaN}, {NaN, NaN, 3}, {-0.0, 0.0, 3}, {2, 1, 1}};
  struct Case {
    const char *Name;
    ExprPtr Cond;
    NdOp Folded;
  };
  const Flags F = flags(1, 0);
  std::vector<Case> Cases;
  Cases.push_back({"ja",
                   both(NdOp::BOOL_AND, one(NdOp::BOOL_NOT, F.Carry),
                        one(NdOp::BOOL_NOT, F.Zero)),
                   NdOp::FLOAT_LESS});
  Cases.push_back({"jae", one(NdOp::BOOL_NOT, F.Carry), NdOp::FLOAT_LESSEQUAL});
  Cases.push_back({"je past jp",
                   both(NdOp::BOOL_AND, F.Zero, one(NdOp::BOOL_NOT, F.Parity)),
                   NdOp::FLOAT_EQUAL});
  Cases.push_back({"jne or jp",
                   both(NdOp::BOOL_OR, one(NdOp::BOOL_NOT, F.Zero), F.Parity),
                   NdOp::FLOAT_NOTEQUAL});
  // Go's `==` reads ZF && !PF, which the simplifier may write with each NaN
  // test apart, or as SETE and SETNP bytes ANDed as integers.
  auto integer = [](ExprPtr E, uint16_t Bytes, bool Cast) {
    if (!Cast) {
      auto Wide = HighExpr::makeUnary(NdOp::INT_ZEXT, std::move(E));
      Wide->Type = NdType::makeInt(Bytes, false);
      return Wide;
    }
    auto View = std::make_shared<HighExpr>();
    View->Kind = ExprKind::Cast;
    View->Type = View->CastTo = NdType::makeInt(Bytes, false);
    View->Operands = {std::move(E)};
    return ExprPtr(View);
  };
  Cases.push_back(
      {"go == apart",
       both(NdOp::BOOL_AND,
            both(NdOp::BOOL_AND,
                 both(NdOp::BOOL_AND,
                      one(NdOp::BOOL_NOT,
                          both(NdOp::FLOAT_LESS, floating(1), floating(0))),
                      one(NdOp::BOOL_NOT,
                          both(NdOp::FLOAT_LESS, floating(0), floating(1)))),
                 one(NdOp::BOOL_NOT, one(NdOp::FLOAT_ISNAN, floating(1)))),
            one(NdOp::BOOL_NOT, one(NdOp::FLOAT_ISNAN, floating(0)))),
       NdOp::FLOAT_EQUAL});
  {
    const Flags Go = flags(1, 0);
    auto Bytes = HighExpr::makeBinop(
        NdOp::INT_AND, integer(integer(Go.Zero, 8, false), 4, true),
        integer(integer(one(NdOp::BOOL_NOT, Go.Parity), 8, false), 4, true));
    Bytes->Type = NdType::makeInt(4, false);
    Cases.push_back(
        {"go == bytes", integer(std::move(Bytes), 1, true), NdOp::FLOAT_EQUAL});
  }
  // A constant is no NaN: testing it adds nothing.
  {
    auto Zero = HighExpr::makeConst(0, 8);
    Zero->Type = NdType::makeFloat(8);
    Cases.push_back({"a constant's NaN test",
                     both(NdOp::BOOL_OR, one(NdOp::FLOAT_ISNAN, floating(0)),
                          one(NdOp::FLOAT_ISNAN, std::move(Zero))),
                     NdOp::FLOAT_ISNAN});
  }
  // A value compared with itself is equal unless it is a NaN.
  const Flags Self = flags(0, 0);
  Cases.push_back(
      {"self je past jp",
       both(NdOp::BOOL_AND, Self.Zero, one(NdOp::BOOL_NOT, Self.Parity)),
       NdOp::BOOL_NOT});
  Cases.push_back({"self jp", Self.Parity, NdOp::FLOAT_ISNAN});
  // VFP puts less in N and unordered in V. GE tests N == V, GT
  // also tests !Z. LE includes unordered, not just less or equal.
  auto N = both(NdOp::FLOAT_LESS, floating(0), floating(1));
  auto Z = both(NdOp::FLOAT_EQUAL, floating(0), floating(1));
  auto GE = both(NdOp::INT_EQUAL, N, F.Parity);
  auto LT = both(NdOp::INT_NOTEQUAL, N, F.Parity);
  Cases.push_back({"N == V", GE, NdOp::FLOAT_LESSEQUAL});
  Cases.push_back({"N != V", LT, NdOp::BOOL_NOT});
  Cases.push_back({"!Z && N == V",
                   both(NdOp::BOOL_AND, one(NdOp::BOOL_NOT, Z), GE),
                   NdOp::FLOAT_LESS});
  Cases.push_back({"Z || N != V", both(NdOp::BOOL_OR, Z, LT), NdOp::BOOL_NOT});
  Cases.push_back({"different flag pairs",
                   both(NdOp::INT_EQUAL, N, flags(2, 1).Parity),
                   NdOp::INT_EQUAL});
  // Another pair's test stays its own.
  const Flags G = flags(2, 0);
  Cases.push_back({"two pairs",
                   both(NdOp::BOOL_AND, one(NdOp::BOOL_NOT, F.Carry),
                        one(NdOp::BOOL_NOT, G.Zero)),
                   NdOp::BOOL_AND});
  for (Case &C : Cases) {
    SCOPED_TRACE(C.Name);
    std::vector<bool> Expected;
    for (const auto &[A, B, X] : Orderings)
      Expected.push_back(holds(C.Cond, A, B, X));
    HighFunc Func;
    Func.Body = {result(0x10, C.Cond)};
    simplifyAllExprs(Func.Body);
    const ExprPtr &Folded = Func.Body[0].RetVal;
    EXPECT_EQ(Folded->Op, C.Folded) << Folded->str();
    for (size_t I = 0; I < Orderings.size(); ++I) {
      const auto &[A, B, X] = Orderings[I];
      EXPECT_EQ(holds(Folded, A, B, X), Expected[I])
          << Folded->str() << " at " << A << ", " << B << ", " << X;
    }
  }

  // Matching flags must not collapse two memory observations.
  auto Read =
      HighExpr::makeLoad(HighExpr::makeConst(0x2000, 8), NdType::makeFloat(8));
  Read->SourceObservedLoad = true;
  auto Different =
      both(NdOp::INT_EQUAL, both(NdOp::FLOAT_LESS, Read, floating(1)),
           both(NdOp::BOOL_OR, one(NdOp::FLOAT_ISNAN, Read),
                one(NdOp::FLOAT_ISNAN, floating(1))));
  HighFunc Kept;
  Kept.Body = {result(0x10, Different)};
  simplifyAllExprs(Kept.Body);
  EXPECT_EQ(Kept.Body[0].RetVal->Op, NdOp::INT_EQUAL);

  // Flags a SETA and a JBE both test live in locals of their own. While names
  // are SSA, each test reads through them to the one comparison it is; a
  // local read alone stays its name, which is no longer.
  auto flag = [](int Id) {
    MedVar V;
    V.Kind = MedVar::Flag;
    V.Id = Id;
    V.Size = 1;
    auto E = HighExpr::makeVar(V);
    E->Type = NdType::makeInt(1, false);
    return E;
  };
  auto define = [&](va_t Address, int Id, ExprPtr Value) {
    HighStmt S;
    S.Kind = StmtKind::Assign;
    S.Addr = Address;
    S.Dst = flag(Id);
    S.Val = std::move(Value);
    return S;
  };
  const Flags H = flags(1, 0);
  HighFunc Func;
  Func.Body = {define(0x10, 5, H.Carry), define(0x11, 6, H.Zero),
               result(0x20, both(NdOp::BOOL_AND, one(NdOp::BOOL_NOT, flag(5)),
                                 one(NdOp::BOOL_NOT, flag(6))))};
  HighFunc Alone;
  Alone.Body = {define(0x10, 5, H.Carry), result(0x20, flag(5))};
  ASSERT_TRUE(foldWordIdentities(Func.Body, HighSSAWords(Func.Body)));
  const ExprPtr &Seta = Func.Body.back().RetVal;
  EXPECT_EQ(Seta->Op, NdOp::FLOAT_LESS) << Seta->str();
  for (size_t I = 0; I < Orderings.size(); ++I) {
    const auto &[A, B, X] = Orderings[I];
    // `ja` holds where the right operand is greater: no NaN, no equality.
    EXPECT_EQ(holds(Seta, A, B, X), A < B) << Seta->str() << " at " << A;
  }
  foldWordIdentities(Alone.Body, HighSSAWords(Alone.Body));
  EXPECT_EQ(Alone.Body.back().RetVal->Kind, ExprKind::Var)
      << Alone.Body.back().RetVal->str();
}
