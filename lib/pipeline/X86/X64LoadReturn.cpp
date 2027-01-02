//===- X64LoadReturn.cpp - Win64 field load results -----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A byte or word zero-extended into EAX gives the same nonnegative int32
/// result even when a caller consumes the full RAX. A narrow store by the
/// caller alone cannot establish the callee's return width.
///
//===----------------------------------------------------------------------===//

#include "X64LoadReturn.h"

#include "neverd/debug/DebugContext.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/NdTypes.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/med/MedIR.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/pipeline/Pipeline.h"

#include "llvm/ADT/ArrayRef.h"

#include <cstddef>
#include <cstdint>

namespace neverd {

void bindWin64LoadResult(const BinaryImage &Img, PipelineResult &Result,
                         const DebugContext *Dbg) {
  // A single selected caller with a single call needs no reconciliation
  // with other declarations of the same external symbol in this unit.
  if (Img.Arch != Arch::X64 || Img.Format != BinaryFormat::COFF ||
      Img.IsRelocatable || Result.MedFuncs.size() != 1)
    return;
  auto &F = Result.MedFuncs.front();
  if (F.CallInfos.size() != 1 || F.SkippedSSA || F.AnalysisOnly)
    return;
  auto &Call = F.CallInfos.front();
  const va_t Target = Call.TargetAddr;
  if (!Target || Target == F.Entry || Call.IsIndirect || Call.SourceCallHint ||
      Call.ArgumentsFromPrototype || Call.SourceCalleeType ||
      Call.IndirectResultArgument || Call.VarArgFixedCount >= 0 ||
      Call.Args.size() != 1 || Call.Args.front().Size != sizeof(uint64_t) ||
      Call.FloatingRegisterArgCount > 0 ||
      Result.CallPrototypeArguments.count(Target) ||
      Result.CallUserPrototypes.count(Target) ||
      size_t(Call.BlockId) >= F.Blocks.size())
    return;
  const auto &Block = F.Blocks[Call.BlockId];
  if (Block.Id != Call.BlockId || size_t(Call.OpIdx) >= Block.Ops.size())
    return;
  const auto &Op = Block.Ops[Call.OpIdx];
  if (Op.Opcode != NdOp::CALL || !Op.NumInputs || !Op.Inputs[0].isConst() ||
      Op.Inputs[0].ConstVal != Target || Op.IsTailCall || Op.DoesNotReturn ||
      Op.ScalarCallSignature || Op.IntegerCallSignature ||
      Op.RegisterReturnFields || Op.CalleeFloatReturnBytes ||
      Op.Output.Kind != MedVar::Reg || Op.Output.Size != sizeof(uint64_t) ||
      Op.Output.RegOff != getTargetRegInfo(Img.Arch).IntReturnReg)
    return;

  // A leaf may have neither a symbol nor a runtime function record. Verify
  // the original direct call and the entire MOVZX [rcx+disp]; RET body.
  const auto *Seg = Img.getSegmentFor(Target);
  if (!Seg || Target - Seg->VA >= Seg->Data.size())
    return;
  const auto Bytes =
      llvm::ArrayRef<uint8_t>(Seg->Data).drop_front(Target - Seg->VA);
  if (Bytes.front() != 0x0f || Img.findImportAt(Target) ||
      Img.isImportStubAt(Target) ||
      (Dbg &&
       (Dbg->resolveCallSignature(Target) || Dbg->resolveFunction(Target))))
    return;
  Decoder Dec;
  if (!Dec.init(Img))
    return;
  const auto *Site = Img.readVA(Op.Addr, 5);
  if (!Site || Site[0] != 0xe8 ||
      Dec.directX86CallTarget({Site, 5}, Op.Addr) != Target)
    return;
  DecodedInsn Load{};
  if (!Dec.decodeOne(Bytes.data(), Bytes.size(), Target, Load) ||
      Load.Id != X86_INS_MOVZX || !Load.Raw || !Load.Raw->detail ||
      Load.Size >= Bytes.size() || Bytes[Load.Size] != 0xc3 ||
      !Img.hasExecutableCodeOwnerRange(Target, Load.Size + 1))
    return;
  const auto &X = Load.Raw->detail->x86;
  if (X.op_count != 2 || X.operands[0].type != X86_OP_REG ||
      X.operands[0].reg != X86_REG_EAX || X.operands[1].type != X86_OP_MEM ||
      X.operands[1].mem.base != X86_REG_RCX ||
      X.operands[1].mem.index != X86_REG_INVALID ||
      X.operands[1].mem.segment != X86_REG_INVALID)
    return;
  Call.SourceCalleeType =
      NdType::makeFunc(NdType::makeInt(sizeof(int32_t)), {NdType::makePtr()});
}

} // namespace neverd
