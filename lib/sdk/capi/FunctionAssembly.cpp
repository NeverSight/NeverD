//===- FunctionAssembly.cpp - Read a function as inline assembly ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "FunctionAssembly.h"

#include "../../backend/c/CIdentifier.h"
#include "FunctionAuditReason.h"
#include "InstructionFlow.h"
#include "JSONText.h"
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
#include <vector>

namespace neverd::sdk {
namespace {

/// Go's assembler is not a machine disassembler. Spell only matching
/// register/immediate forms from the decoder's source-first reading.
/// A single unsupported form keeps the whole function in native syntax.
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

/// An image can supply arbitrary bytes as a symbol name. Do not let a name
/// end a Go block comment, introduce a physical row or splice two C lines.
std::string namedReference(llvm::StringRef Kind, llvm::StringRef Name) {
  const std::string Text = jsonSafeText(demangledName(Name));
  if (Text.empty() || llvm::StringRef(Text).contains("*/") ||
      Text.ends_with('\\') ||
      llvm::any_of(Text, [](unsigned char C) { return C < 0x20; }))
    return {};
  return (Kind + ": " + Text).str();
}

/// Use the same instruction-local facts as disassembly. In particular,
/// a register call is not a direct call, and a slot is not its contents.
std::string referenceComment(Session &S, InstructionFlowScratch &Scratch,
                             const DecodedInsn &DI) {
  if (S.Img.hasUnappliedCodeRelocation(DI.Addr, DI.Size))
    return {};
  const auto Flow = Scratch.summarize(S.Img, S.Dec, DI);
  const bool Call = Flow.Kind == "call" && Flow.Target != InvalidVA;
  if (!Call && (Flow.Refs.empty() || Flow.Kind == UnliftedFlow))
    return {};
  const va_t Address = Call ? Flow.Target : Flow.Refs.front().To;
  if (!Call && llvm::any_of(Flow.Refs, [&](const InstructionRef &Ref) {
        return Ref.To != Address;
      }))
    return {};

  if (!S.AssemblyNames) {
    Session::AssemblyNameIndex Index;
    Index.Imports = S.Img.getImportAddressNames();
    for (const auto &Sym : S.Img.Symbols)
      if (!Sym.IsFunc && !Sym.IsSection && !Sym.Name.empty() &&
          Sym.Origin != NameOrigin::Synthesized)
        Index.Data.try_emplace(Sym.Addr, Sym.Name);
    S.AssemblyNames = std::move(Index);
  }
  const auto &Names = *S.AssemblyNames;
  if (!Call)
    S.UserReads.note(Address);
  if (auto I = S.Renames.find(Address); I != S.Renames.end())
    return namedReference(Call ? "call" : "data", I->second);
  if (auto I = Names.Imports.find(Address); I != Names.Imports.end())
    return namedReference("import", I->second);
  if (Call) {
    if (auto Index = S.functionIndexAt(Address)) {
      const auto &F = S.Functions[*Index];
      if (F.Origin != NameOrigin::Synthesized)
        return namedReference("call", F.Name);
    }
  } else if (auto I = Names.Data.find(Address); I != Names.Data.end()) {
    return namedReference("data", I->second);
  }
  return {};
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
  auto SourceFirst = [&](const DecodedInsn &DI) {
    const auto *Bytes = S.Img.readVA(DI.Addr, DI.Size);
    return Bytes
               ? Printer.att(S.Img.Arch, DI.Addr, {Bytes, DI.Size}, DI.Raw->id)
               : nullptr;
  };
  auto Spell = [&](const DecodedInsn *DI, llvm::StringRef Native) {
    if (!X86 || !DI || !ATT)
      return Native.str();
    const auto *Other = SourceFirst(*DI);
    if (!Other)
      throw std::runtime_error("no matching AT&T instruction at " +
                               vaHex(DI->Addr));
    std::string Text = Other->mnemonic;
    if (*Other->op_str)
      Text += std::string(" ") + Other->op_str;
    return Text;
  };
  auto Format = [&](llvm::StringRef Text, llvm::StringRef Diagnostic,
                    bool Definition = false) {
    std::string Line;
    if (Go || IntelBlock)
      Line = (Definition ? "    " : "        ") + Text.str();
    else if (Rust)
      Line = "        \"" + escapeCString(Text) + "\",";
    else
      Line = "        \"" + escapeCString(Text) + "\\n\\t\"";
    if (!Diagnostic.empty())
      Line += "  // " + Diagnostic.str();
    return Line + "\n";
  };

  const LowFunc *Function = S.findLowFunc(Entry);
  auto Decode = [&](const PhysicalInstruction &Inst) {
    DecodedInsn DI;
    if (!decodeRecoveredInstruction(S, Inst.Address, Inst.Size,
                                    Inst.Owner->Mode, DI))
      throw std::runtime_error(S.LastError);
    return DI;
  };
  LocalLabels Labels;
  std::string Name;
  std::map<va_t, std::string> Lines;
  llvm::SmallVector<PhysicalInstruction, 32> Instructions;
  std::vector<std::string> GoLines;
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
    Instructions = recoveredInstructions(*Function, 0);
    if (Instructions.empty())
      throw std::runtime_error("no recovered instructions at " + vaHex(Entry));
    // Decide before emitting even the first page. Never mix Go source-first
    // and Intel destination-first operands, or translate a partial listing.
    if (Go && X86) {
      for (const auto &Inst : Instructions) {
        const auto *Other = SourceFirst(Decode(Inst));
        auto Text = Other ? goInstruction(*Other) : std::nullopt;
        if (!Text) {
          GoLines.clear();
          break;
        }
        GoLines.push_back(std::move(*Text));
      }
    }
  } else {
    throw std::runtime_error(missingPipelineFunctionReason(
        S.PipeResult, Entry, "no recovered instructions at " + vaHex(Entry)));
  }
  // The physical prologue and epilogue belong to the listing. This is not
  // a change to the recovered prototype or an attribute on exported source.
  std::string Header;
  if (Rust)
    Emit("#[unsafe(naked)]\n", {});
  else if (!Go)
    Header = IntelBlock ? "__declspec(naked) " : "__attribute__((naked)) ";
  // Do not fabricate a type or parameter list for an unavailable definition.
  if (Signature.empty()) {
    const char *Prefix = Go ? "func " : Rust ? "fn " : "";
    Header += Prefix + Name + "(/* signature unavailable */)";
  } else {
    Header += Signature;
  }
  Emit(Header + " {\n", {});
  if (Go) {
    const char *Syntax = !GoLines.empty() ? ""
                         : !X86           ? "; native"
                         : ATT            ? "; native AT&T"
                                          : "; native Intel";
    Emit(std::string("    /* Go asm (naked") + Syntax + ")\n", {});
  } else {
    Emit(Rust         ? "    core::arch::naked_asm!(\n"
         : IntelBlock ? "    __asm {\n"
                      : "    __asm__ volatile(\n",
         {});
  }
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
  } else if (!GoLines.empty()) {
    // goInstruction accepts no control operands or memory references.
    for (const auto &[I, Text] : llvm::enumerate(GoLines))
      Emit(Format(Text, {}), {Instructions[I].Address});
  } else {
    auto Read = [&](const DecodedInsn &DI) {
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
      Labels.consider(Inst.Address, Read(Decode(Inst)), *B.Immediate, B.Mode,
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
    InstructionFlowScratch Scratch;
    for (const auto &Inst : Instructions)
      EmitInstruction(Inst.Address, [&] {
        const auto DI = Decode(Inst);
        const auto Text = Read(DI);
        return Format(Text, referenceComment(S, Scratch, DI));
      });
  }
  if (Rust)
    Emit(X86 && ATT ? "        options(raw, att_syntax)\n"
                    : "        options(raw)\n",
         {});
  Emit(Go           ? "    */\n}\n"
       : IntelBlock ? "    }\n}\n"
                    : "    );\n}\n",
       {});
}

} // namespace neverd::sdk
