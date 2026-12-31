//===- FunctionAssembly.cpp - Read a function as inline assembly ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "FunctionAssembly.h"

#include "../../backend/c/CIdentifier.h"
#include "FunctionAuditReason.h"
#include "PartialSource.h"
#include "RecoveredInstructions.h"
#include "SessionImpl.h"
#include "X86/InlineAssemblyView.h"

#include "neverd/backend/c/dialect/SourceDialect.h"
#include "neverd/backend/c/render/CTypeFormat.h"
#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <stdexcept>

namespace neverd::sdk {
namespace {

/// Go's assembler is not a machine disassembler. Spell only matching
/// register/immediate forms from the decoder's source-first reading.
/// Memory addressing, branches and unfamiliar forms keep their native text.
std::optional<std::string> goInstruction(const cs_insn &I) {
  llvm::StringRef Op(I.mnemonic);
  if ((Op == "retq" || Op == "retl" || Op == "ret") && !*I.op_str)
    return "RET";
  if (!Op.ends_with("l") && !Op.ends_with("q"))
    return {};
  if (!llvm::is_contained(
          {"mov", "add", "sub", "and", "or", "xor", "inc", "dec", "neg", "not"},
          Op.drop_back()))
    return {};
  std::string Line = Op.upper();
  llvm::StringRef Rest(I.op_str);
  while (!Rest.empty()) {
    auto [Operand, Next] = Rest.split(',');
    Rest = Next;
    Operand = Operand.trim();
    Line += ' ';
    if (Operand.starts_with("$")) {
      Line += Operand;
    } else {
      if (!Operand.consume_front("%"))
        return {};
      if (Operand.starts_with("r") && Operand.size() > 1 &&
          llvm::isDigit(Operand[1])) {
        Operand.consume_back("d");
      } else if (!Operand.consume_front("e") && !Operand.consume_front("r")) {
        return {};
      }
      if (!llvm::all_of(Operand, [](char C) { return llvm::isAlnum(C); }))
        return {};
      Line += Operand.upper();
    }
    if (!Next.empty())
      Line += ',';
  }
  return Line;
}

} // namespace

void emitFunctionAssembly(Session &S, va_t Entry, SourceDialect Language,
                          bool ATT, llvm::StringRef Signature,
                          const PipelineFunctionAudit *Partial,
                          AssemblySink Emit) {
  const bool Rust = Language == SourceDialect::Rust;
  const bool Go = Language == SourceDialect::Go;
  const bool X86 = S.Img.Arch == Arch::X86 || S.Img.Arch == Arch::X64;
  const bool IntelBlock = X86 && !ATT && !Rust && !Go;
  x86::InlineAssemblyView Printer;
  auto Format = [&](const DecodedInsn *DI, llvm::StringRef Native,
                    llvm::StringRef Diagnostic) {
    std::string Text = Native.str();
    if (X86 && DI && (ATT || Go)) {
      const auto *Bytes = S.Img.readVA(DI->Addr, DI->Size);
      const auto *Other = Bytes ? Printer.att(S.Img.Arch, DI->Addr,
                                              {Bytes, DI->Size}, DI->Raw->id)
                                : nullptr;
      if (Go) {
        if (Other)
          if (auto Spelling = goInstruction(*Other))
            Text = std::move(*Spelling);
      } else {
        if (!Other)
          throw std::runtime_error("no matching AT&T instruction at " +
                                   vaHex(DI->Addr));
        Text = Other->mnemonic;
        if (*Other->op_str)
          Text += std::string(" ") + Other->op_str;
      }
    }
    std::string Line;
    if (Go || IntelBlock)
      Line = "        " + Text;
    else if (Rust)
      Line = "            \"" + escapeCString(Text) + "\",";
    else
      Line = "        \"" + escapeCString(Text) + "\\n\\t\"";
    if (!Diagnostic.empty())
      Line += "  // " + Diagnostic.str();
    return Line + "\n";
  };

  const LowFunc *Function = S.findLowFunc(Entry);
  std::string Name;
  std::map<va_t, std::string> Lines;
  if (Partial) {
    Lines = partialInstructionLines(S, *Partial, Format, Name);
    if (Lines.empty())
      throw std::runtime_error(functionAuditReason(*Partial));
    Emit("/* Partial assembly: independent instructions; effects unknown. */\n",
         std::nullopt);
  } else if (Function) {
    Name = canonicalizeCProjectionIdentifier(Function->Name,
                                             "sub_" + llvm::utohexstr(Entry));
  } else {
    throw std::runtime_error(missingPipelineFunctionReason(
        S.PipeResult, Entry, "no recovered instructions at " + vaHex(Entry)));
  }
  // Do not fabricate a type or parameter list for an unavailable definition.
  if (Signature.empty()) {
    const char *Prefix = Go ? "func " : Rust ? "fn " : "";
    Emit(Prefix + Name + "(/* signature unavailable */) {\n", std::nullopt);
  } else {
    Emit(Signature.str() + " {\n", std::nullopt);
  }
  Emit(Go           ? "    /* Go asm\n"
       : Rust       ? "    unsafe {\n        core::arch::asm!(\n"
       : IntelBlock ? "    __asm {\n"
                    : "    __asm__ volatile(\n",
       std::nullopt);
  if (Partial) {
    for (const auto &[Address, Line] : Lines)
      Emit(Line, Address);
  } else {
    const auto Instructions = recoveredInstructions(*Function, 0);
    if (Instructions.empty())
      throw std::runtime_error("no recovered instructions at " + vaHex(Entry));
    for (const auto &Inst : Instructions) {
      DecodedInsn DI;
      if (!decodeRecoveredInstruction(S, Inst.Address, Inst.Size,
                                      Inst.Owner->Mode, DI))
        throw std::runtime_error(S.LastError);
      std::string Native = DI.Raw->mnemonic;
      if (*DI.Raw->op_str)
        Native += std::string(" ") + DI.Raw->op_str;
      Emit(Format(&DI, Native, {}), Inst.Address);
    }
  }
  if (Rust)
    Emit(X86 && ATT ? "            options(raw, att_syntax)\n"
                    : "            options(raw)\n",
         std::nullopt);
  Emit(Go           ? "    */\n}\n"
       : Rust       ? "        );\n    }\n}\n"
       : IntelBlock ? "    }\n}\n"
                    : "    );\n}\n",
       std::nullopt);
}

} // namespace neverd::sdk
