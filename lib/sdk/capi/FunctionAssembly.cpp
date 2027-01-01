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
#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/LowIR.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"

#include <algorithm>
#include <map>
#include <set>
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

/// Plan references before emitting any rows, including branches to the entry
/// or across a page boundary. Only a proven direct transfer can get here.
struct LocalLabels {
  struct Branch {
    LowControlTarget Target;
    std::string Prefix;
  };
  std::map<va_t, Branch> Branches;
  std::map<va_t, std::string> Names;
  std::set<va_t> Interior;
  va_t CoveredEnd = 0;

  /// An alternate path can decode the middle of an earlier instruction.
  /// Preserve both rows, but a linear listing cannot define a label there.
  void visitInAddressOrder(va_t Address, uint16_t Size) {
    if (Address < CoveredEnd)
      Interior.insert(Address);
    CoveredEnd = std::max(CoveredEnd, Address + Size);
  }

  void consider(va_t Address, llvm::StringRef Text, va_t RawTarget,
                InstructionMode Mode, LowInstructionTargetMode TargetMode,
                uint16_t PointerSize) {
    auto Target =
        canonicalizeLowControlTarget(RawTarget, Mode, TargetMode, PointerSize);
    if (!Target) {
      llvm::consumeError(Target.takeError());
      return;
    }
    // Check the printer's final scalar operand, not arbitrary numbers in
    // the instruction (e.g. the bit index in AArch64 TBZ). Unknown spellings
    // keep the complete original instruction.
    const auto Last = Text.find_last_of(" ,\t");
    if (Last == llvm::StringRef::npos)
      return;
    auto Operand = Text.drop_front(Last + 1);
    Operand.consume_front("#");
    va_t Value;
    if (Operand.getAsInteger(0, Value) || Value != RawTarget)
      return;
    Branches.emplace(Address, Branch{*Target, Text.take_front(Last + 1).str()});
  }

  void resolve(llvm::function_ref<bool(LowControlTarget)> IsStart, bool Rust,
               bool Plain) {
    for (auto I = Branches.begin(); I != Branches.end();) {
      const auto Target = I->second.Target;
      if (Interior.contains(I->first) || Interior.contains(Target.Address) ||
          !IsStart(Target)) {
        I = Branches.erase(I);
        continue;
      }
      Names.try_emplace(Target.Address);
      ++I;
    }
    size_t Next = 2;
    for (auto &[Address, Name] : Names) {
      if (!Rust) {
        Name = (Plain ? "loc_" : ".Lloc_") + llvm::utohexstr(Address);
        continue;
      }
      // Rust inline asm uses directional numeric labels. Avoid names made
      // entirely of 0 and 1, which can be parsed as binary literals on x86.
      do {
        Name = std::to_string(Next++);
      } while (Name.find_first_not_of("01") == std::string::npos);
    }
  }
};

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
  auto Spell = [&](const DecodedInsn *DI, llvm::StringRef Native) {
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
    return Text;
  };
  auto Format = [&](llvm::StringRef Text, llvm::StringRef Diagnostic,
                    bool Definition = false) {
    std::string Line;
    if (Go || IntelBlock)
      Line = (Definition ? "    " : "        ") + Text.str();
    else if (Rust)
      Line = "            \"" + escapeCString(Text) + "\",";
    else
      Line = "        \"" + escapeCString(Text) + "\\n\\t\"";
    if (!Diagnostic.empty())
      Line += "  // " + Diagnostic.str();
    return Line + "\n";
  };

  const LowFunc *Function = S.findLowFunc(Entry);
  LocalLabels Labels;
  std::string Name;
  std::map<va_t, std::string> Lines;
  if (Partial) {
    struct Start {
      uint16_t Size;
      std::optional<InstructionMode> Mode;
    };
    std::map<va_t, Start> Starts;
    auto Print = [&](const PartialInstruction &I) {
      auto Text = Spell(I.Decoded, I.Text);
      if (!I.Decoded)
        return Format(Text, I.Diagnostic);
      const auto Address = I.Decoded->Addr;
      const auto Mode =
          I.Reader ? std::optional(I.Reader->currentMode()) : std::nullopt;
      Starts[Address] = {I.Decoded->Size, Mode};
      if (Mode && I.BranchTarget != InvalidVA)
        Labels.consider(Address, Text, I.BranchTarget, *Mode,
                        I.Reader->controlTargetMode(*I.Decoded, *Mode),
                        S.Img.getPointerSize());
      return Format(Text, I.Diagnostic);
    };
    Lines = partialInstructionLines(S, *Partial, Print, Name);
    if (Lines.empty())
      throw std::runtime_error(functionAuditReason(*Partial));
    for (const auto &[Address, Site] : Starts)
      Labels.visitInAddressOrder(Address, Site.Size);
    Labels.resolve(
        [&](LowControlTarget T) {
          auto I = Starts.find(T.Address);
          return I != Starts.end() && I->second.Mode == T.Mode;
        },
        Rust, Go || IntelBlock);
    Emit("/* Partial assembly: independent instructions; effects unknown. */\n",
         {});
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
    Emit(Prefix + Name + "(/* signature unavailable */) {\n", {});
  } else {
    Emit(Signature.str() + " {\n", {});
  }
  Emit(Go           ? "    /* Go asm\n"
       : Rust       ? "    unsafe {\n        core::arch::asm!(\n"
       : IntelBlock ? "    __asm {\n"
                    : "    __asm__ volatile(\n",
       {});
  auto Comment = [&](va_t Address) -> std::string {
    return Rust ? "loc_" + llvm::utohexstr(Address) : "";
  };
  auto EmitInstruction = [&](va_t Address, auto Plain) {
    if (auto I = Labels.Names.find(Address); I != Labels.Names.end())
      Emit(Format(I->second + ":", Comment(Address), true),
           {{}, I->second, Address});
    auto I = Labels.Branches.find(Address);
    if (I == Labels.Branches.end()) {
      Emit(Plain(), {Address});
      return;
    }
    const auto Target = I->second.Target.Address;
    std::string Token = Labels.Names.at(Target);
    if (Rust)
      Token += Target > Address ? 'f' : 'b';
    Emit(Format(I->second.Prefix + Token, Comment(Target)),
         {Address, Token, Target});
  };
  if (Partial) {
    for (const auto &[Address, Line] : Lines)
      EmitInstruction(Address, [&] { return llvm::StringRef(Line); });
  } else {
    const auto Instructions = recoveredInstructions(*Function, 0);
    if (Instructions.empty())
      throw std::runtime_error("no recovered instructions at " + vaHex(Entry));
    auto Read = [&](const PhysicalInstruction &Inst) {
      DecodedInsn DI;
      if (!decodeRecoveredInstruction(S, Inst.Address, Inst.Size,
                                      Inst.Owner->Mode, DI))
        throw std::runtime_error(S.LastError);
      std::string Native = DI.Raw->mnemonic;
      if (*DI.Raw->op_str)
        Native += std::string(" ") + DI.Raw->op_str;
      return Spell(&DI, Native);
    };
    for (const auto &Inst : Instructions) {
      Labels.visitInAddressOrder(Inst.Address, Inst.Size);
      const auto &B = *Inst.Owner;
      if (!isDirectBranchHead(Inst.Address, B) ||
          (!B.DelaySlot &&
           hasLowInstructionControlFlag(
               B.ControlFlags, LowInstructionControlFlag::InstructionGuard)) ||
          S.Img.hasUnappliedCodeRelocation(Inst.Address, Inst.Size))
        continue;
      Labels.consider(Inst.Address, Read(Inst), *B.Immediate, B.Mode,
                      B.TargetMode, S.Img.getPointerSize());
    }
    Labels.resolve(
        [&](LowControlTarget T) {
          auto I = llvm::lower_bound(Instructions, T.Address,
                                     [](const auto &Inst, va_t Address) {
                                       return Inst.Address < Address;
                                     });
          return I != Instructions.end() && I->Address == T.Address &&
                 I->Owner->Mode == T.Mode;
        },
        Rust, Go || IntelBlock);
    for (const auto &Inst : Instructions)
      EmitInstruction(Inst.Address, [&] { return Format(Read(Inst), {}); });
  }
  if (Rust)
    Emit(X86 && ATT ? "            options(raw, att_syntax)\n"
                    : "            options(raw)\n",
         {});
  Emit(Go           ? "    */\n}\n"
       : Rust       ? "        );\n    }\n}\n"
       : IntelBlock ? "    }\n}\n"
                    : "    );\n}\n",
       {});
}

} // namespace neverd::sdk
