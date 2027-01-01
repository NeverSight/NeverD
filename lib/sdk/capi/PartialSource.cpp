//===- PartialSource.cpp - Instruction-local pseudocode ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "PartialSource.h"

#include "../../backend/c/CIdentifier.h"
#include "../../ir/low/LowInstructionSlice.h"
#include "InstructionFlow.h"
#include "SessionImpl.h"

#include "neverd/backend/c/render/HighC/HighCIntrinsicRender.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/StringExtras.h"

#include <map>
#include <set>

namespace neverd::sdk {
namespace {

std::string operand(const NdVar &V, const TargetRegInfo &Regs) {
  if (V.isConst())
    return vaHex(V.Offset);
  if (V.isReg() && Regs.GetRegName)
    if (const char *Name = Regs.GetRegName(V.Offset, V.Size))
      return llvm::StringRef(Name).lower();
  const char *Space = V.isTemp()  ? "t"
                      : V.isReg() ? "reg"
                      : V.isRam() ? "mem"
                                  : "stack";
  return Space + llvm::utohexstr(V.Offset) + "_" + std::to_string(V.Size);
}

/// Spell the lifter's actual operations. Never carry values between rows:
/// even a known-length instruction can change arbitrary registers and memory.
std::string statements(llvm::ArrayRef<LowOp> Ops, const TargetRegInfo &Regs) {
  std::string Text;
  for (const LowOp &Op : Ops) {
    if (Op.Opcode == NdOp::RETURN) {
      Text += " return;";
      continue;
    }
    Text += " ";
    if (Op.Output.Size)
      Text += operand(Op.Output, Regs) + " = ";
    if (Op.Opcode == NdOp::COPY) {
      Text += operand(Op.Inputs[0], Regs);
    } else {
      unsigned First = 0;
      const char *Name = ndOpName(Op.Opcode);
      if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
          Op.Inputs[0].isConst())
        if (const char *IntrinsicName =
                intrinsicName(static_cast<Intrinsic>(Op.Inputs[0].Offset))) {
          Name = IntrinsicName;
          First = 1;
        }
      Text += Name;
      Text += "(";
      for (unsigned I = First; I < Op.NumInputs; ++I) {
        if (I != First)
          Text += ", ";
        Text += operand(Op.Inputs[I], Regs);
      }
      Text += ")";
    }
    Text += ";";
  }
  return Text;
}

} // namespace

std::map<va_t, std::string>
partialInstructionLines(Session &S, const PipelineFunctionAudit &Audit,
                        PartialInstructionPrinter Print, std::string &Name) {
  const auto &Image = S.Img;
  const auto &Regs = getTargetRegInfo(Image.Arch);
  const std::set<va_t> Failed(Audit.DecodeFailures.begin(),
                              Audit.DecodeFailures.end());
  const std::set<va_t> Unsupported(Audit.UnsupportedInstructions.begin(),
                                   Audit.UnsupportedInstructions.end());
  std::map<va_t, std::string> Lines;
  auto Refused = [&](va_t Address, const DecodedInsn *DI,
                     const std::string &Instruction) {
    const std::string Diagnostic =
        std::string(Failed.contains(Address) ? "decode failure"
                                             : "unsupported instruction") +
        " at " + vaHex(Address) + "; effects unknown";
    if (Print)
      return Print({DI, Instruction, Diagnostic});
    const auto Asm = Image.Arch == Arch::X86 || Image.Arch == Arch::X64
                         ? renderX86AsmStatement(Instruction.c_str(), {})
                         : renderARMAsmStatement(Instruction.c_str(), {});
    return Asm + "; /* " + Diagnostic + " */";
  };
  auto Visit = [&](size_t, Decoder &Dec, const DecodedInsn &DI,
                   InstructionFlowScratch &Scratch) {
    if (!Image.hasExecutableCodeOwnerRange(DI.Addr, DI.Size))
      return;
    std::string Instruction = DI.Raw->mnemonic;
    if (*DI.Raw->op_str)
      Instruction += std::string(" ") + DI.Raw->op_str;
    if (Failed.contains(DI.Addr) || Unsupported.contains(DI.Addr) ||
        Image.hasUnappliedCodeRelocation(DI.Addr, DI.Size)) {
      Lines[DI.Addr] = Refused(DI.Addr, &DI, Instruction);
      return;
    }
    const auto Flow = Scratch.summarize(Image, Dec, DI);
    if (Flow.Kind == UnliftedFlow) {
      Lines[DI.Addr] = Refused(DI.Addr, &DI, Instruction);
      return;
    }
    if (!Print) {
      Lines[DI.Addr] = "/* " + vaHex(DI.Addr) + ": " + Instruction + " */" +
                       statements(Scratch.operations(), Regs);
      return;
    }
    // Without a recovered boundary, use the same guard test as the CFG.
    // A predicated store can skip to the next PC, but its displacement is
    // not a branch operand. A delayed unit still has its head's transfer.
    const bool Direct = (Flow.Kind == "jump" || Flow.Kind == "cjump") &&
                        (Flow.DelaySlotBytes ||
                         !neverd::detail::hasInstructionGuard(
                             Scratch.operations(), DI.Addr + DI.Size, false));
    Lines[DI.Addr] =
        Print({&DI, Instruction, {}, &Dec, Direct ? Flow.Target : InvalidVA});
  };

  (void)S.synchronizeFunctions();
  auto Page = functionPage(S, Audit.Entry, 1);
  FuncInfo Selected{Audit.Entry, 0, Audit.Name};
  if (Page.Functions.empty() || Page.Functions.front()->Entry != Audit.Entry)
    Page.Functions = {&Selected};
  // The ordinary listing owns extents, unsized jump traversal, outlying
  // chunks and decoder modes. It can read beyond an unlifted instruction
  // of known size, but stops at bytes whose length the decoder rejects.
  if (!Unsupported.empty() && !decodeFunctions(Image, Page, Visit))
    return {};

  // A failed linear read does not invalidate other arms of the final CFG.
  // Read their proven starts independently, never by guessing the next PC.
  Decoder Dec;
  if (!Dec.init(Image))
    return {};
  InstructionFlowScratch Scratch;
  for (va_t Address : Audit.NativeInstructionAddresses)
    if (!Lines.contains(Address) && !Failed.contains(Address))
      decodeNativeRange(Image, Dec, Address, 0, 1,
                        [&](const DecodedInsn &DI, const uint8_t *, int) {
                          Visit(0, Dec, DI, Scratch);
                          return false;
                        });
  // The listing decoder need not recognize every lift-only encoding.
  // A byte directive identifies the offending byte, not a guessed width.
  for (const auto *Sites : {&Failed, &Unsupported})
    for (va_t Address : *Sites) {
      if (Lines.contains(Address))
        continue;
      const auto *Byte = Image.readVA(Address, 1);
      if (!Byte)
        return {};
      Lines[Address] = Refused(Address, nullptr,
                               ".byte 0x" + llvm::utohexstr(*Byte, true, 2));
    }
  Name = canonicalizeCProjectionIdentifier(
      Page.Functions.front()->Name, "sub_" + llvm::utohexstr(Audit.Entry));
  return Lines;
}

PartialSource renderPartialSource(Session &S,
                                  const PipelineFunctionAudit &Audit) {
  std::string Name;
  const auto Lines = partialInstructionLines(S, Audit, {}, Name);
  if (Lines.empty())
    return {};
  PartialSource Result;
  Result.Text = "/* Partial pseudocode: independent instructions in address "
                "order; not for recompilation. */\n" +
                Name + "() {\n";
  for (const auto &[Address, Line] : Lines) {
    Result.Rows.emplace_back(Result.Text.size(), Address);
    Result.Text += "    " + Line + "\n";
  }
  Result.Text += "}\n";
  return Result;
}

} // namespace neverd::sdk
