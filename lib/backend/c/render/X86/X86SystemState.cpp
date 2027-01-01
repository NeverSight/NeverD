//===- X86SystemState.cpp - System instruction C rendering --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep system operands and completion tied to the LLVM assembly contract.
/// Memory remains instruction-owned, including conditional ARPL writes.
//===----------------------------------------------------------------------===//

#include "X86SystemState.h"

#include "../../X86/WindowsStartup.h"

#include "neverd/backend/llvm/X86/X64GuestEntryAsm.h"
#include "neverd/backend/llvm/X86/X86SystemRegisterAsm.h"
#include "neverd/ir/high/HighIR.h"
#include "neverd/ir/med/X86/X64GuestEntry.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/Instructions.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/ModRef.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <iterator>
#include <stdexcept>

namespace neverd {

static std::string interruptedField(uint64_t Reg) {
  return x64GuestEntryName(Reg, isX64EntryVector(Arch::X64, Reg, 16) ? 16 : 8);
}

std::string x64InterruptedValue(uint64_t Register) {
  return "__neverd_entry->" + interruptedField(Register);
}

bool writeX64InterruptedEntry(llvm::raw_ostream &OS, llvm::StringRef Signature,
                              llvm::StringRef Name, llvm::StringRef Result,
                              llvm::StringRef Declarator, unsigned Arguments,
                              llvm::ArrayRef<uint64_t> Registers) {
  static constexpr llvm::StringLiteral SysV[] = {"rdi", "rsi", "rdx",
                                                 "rcx", "r8",  "r9"};
  static constexpr llvm::StringLiteral Win64[] = {"rcx", "rdx", "r8", "r9"};
  if (Arguments > std::size(SysV) ||
      !keepsInterruptedRegisters(
          Arch::X64,
          [&](uint64_t Reg) { return llvm::is_contained(Registers, Reg); }) ||
      !Declarator.consume_front(Name) || !Declarator.consume_front("(") ||
      !Declarator.consume_back(")") || Declarator.contains("..."))
    return false;

  // Neither several memory-output asms nor one wide asm can prevent the
  // compiler's prologue (including the stack-guard load) from using RAX.
  // Save the incoming registers before entering any compiler-generated code.
  // Reserve Win64 home space and outgoing arguments below the snapshot. Put
  // the vectors first so the C layout needs no padding between fields.
  const unsigned Base = llvm::alignTo(8 * std::max(4u, Arguments + 1), 16);
  const auto Tag = ("__neverd_saved_" + Name).str();
  std::string Fields, Saves;
  llvm::raw_string_ostream Members(Fields), Instructions(Saves);
  unsigned Offset = Base;
  for (bool Vector : {true, false})
    for (uint64_t Reg : Registers) {
      if (Vector != isX64EntryVector(Arch::X64, Reg, 16))
        continue;
      if (!Vector && !isX86EntryGPR(Arch::X64, Reg, 8))
        return false;
      const auto Field = interruptedField(Reg);
      Members << (Vector ? "    unsigned __int128 " : "    uint64_t ") << Field
              << ";\n";
      Instructions << "        \"" << (Vector ? "movdqu {%%" : "mov{q %%")
                   << Field << ", " << Offset << "(%%rsp)| [rsp + " << Offset
                   << "], " << Field << "}\\n\\t\"\n";
      Offset += Vector ? 16 : 8;
    }
  // RSP is eight bytes shy of 16-byte alignment at entry, not at a call.
  const unsigned Frame = llvm::alignTo(Offset, 16) + 8;
  const auto Body = ("__neverd_interrupted_" + Name).str();
  OS << "__attribute__((naked)) " << Signature
     << " {\n    __asm__ volatile(\n"
        "        \"sub{q $"
     << Frame << ", %%rsp| rsp, " << Frame << "}\\n\\t\"\n"
     << Saves;
  auto PassSnapshot = [&](llvm::ArrayRef<llvm::StringLiteral> Words) {
    // Win64 arguments after the fourth are above the old home area, not
    // above the new one. Copy them before appending the private argument.
    for (unsigned I = Words.size(); I < Arguments; ++I) {
      const unsigned From = Frame + 8 * (I + 1);
      OS << "        \"mov{q " << From << "(%%rsp), %%rax| rax, [rsp + " << From
         << "]}\\n\\t\"\n"
         << "        \"mov{q %%rax, " << 8 * I << "(%%rsp)| [rsp + " << 8 * I
         << "], rax}\\n\\t\"\n";
    }
    const bool OnStack = Arguments >= Words.size();
    const auto Dest = OnStack ? llvm::StringLiteral("rax") : Words[Arguments];
    OS << "        \"lea{q " << Base << "(%%rsp), %%" << Dest << "| " << Dest
       << ", [rsp + " << Base << "]}\\n\\t\"\n";
    if (OnStack) {
      const unsigned Slot =
          Words.size() == std::size(Win64) ? 8 * Arguments : 0;
      OS << "        \"mov{q %%rax, " << Slot << "(%%rsp)| [rsp + " << Slot
         << "], rax}\\n\\t\"\n";
    }
  };
  OS << "#ifdef _WIN32\n";
  PassSnapshot(Win64);
  OS << "#else\n";
  PassSnapshot(SysV);
  OS << "#endif\n"
        "        \"call "
     << Body
     << "\\n\\t\"\n"
        "        \"add{q $"
     << Frame << ", %%rsp| rsp, " << Frame
     << "}\\n\\t\"\n        \"ret\" : : : \"memory\");\n}\n"
     << "struct " << Tag << " {\n"
     << Fields << "};\n";
  const auto Private = (Result + " " + Body + "(" +
                        (Arguments ? Declarator + ", " : llvm::Twine()) +
                        "const struct " + Tag + " *__neverd_entry)")
                           .str();
  OS << "static " << Private << " __asm__(\"" << Body << "\");\n"
     << "static __attribute__((used, noinline)) " << Private << " {\n";
  return true;
}

std::string renderX64LinuxBootJump(uint32_t Target, uint32_t BootParams) {
  return "__asm__ volatile(\"jmp {*%0|%0}\" : : \"a\"((uint64_t)0x" +
         llvm::utohexstr(Target) + "), \"S\"((uint64_t)0x" +
         llvm::utohexstr(BootParams) + ") : \"memory\");\n";
}

std::optional<std::string>
renderX86EntryWords(Arch A, llvm::ArrayRef<X86EntryWord> Inputs) {
  // Even at -O0 assigning the first asm's memory output to a C
  // temporary can reuse EAX before the last asm snapshots it. One
  // instruction template makes all inputs simultaneous to the compiler.
  if (Inputs.size() < 2 || Inputs.size() > X86EntryWord::Registers)
    return std::nullopt;
  unsigned Seen = 0;
  std::string Body, Outputs, Clobbers;
  const X86EntryWord *Frame = nullptr;
  unsigned Index = 0;
  for (const auto &[I, Word] : llvm::enumerate(Inputs)) {
    if (!isX86EntryGPR(A, Word.Register, Word.Bytes) ||
        Word.Destination.empty() ||
        llvm::any_of(Inputs.take_front(I), [&](const X86EntryWord &Earlier) {
          return Earlier.Destination == Word.Destination;
        }))
      return std::nullopt;
    const auto Bit = 1u << (Word.Register / 8);
    if (Seen & Bit)
      return std::nullopt;
    Seen |= Bit;
    // The caller's frame pointer is already saved by the prologue.
    // Materialize it only after every live register has been captured.
    if (Word.Register == x86reg::RBP) {
      Frame = &Word;
      continue;
    }
    const auto Name = x64GuestEntryName(Word.Register, Word.Bytes);
    const auto Slot = "%" + std::to_string(Index);
    if (Index) {
      Body += "\\n\\t";
      Outputs += ", ";
    }
    ++Index;
    Body += Word.Bytes == 8 ? "mov{q %%" : "mov{l %%";
    Body += Name + ", " + Slot + "| " + Slot + ", " + Name + "}";
    Outputs += "\"=m\"(" + Word.Destination + ")";
    Clobbers += "\"" + Name + "\", ";
  }
  auto Result = "__asm__ volatile(\"" + Body + "\" : " + Outputs +
                " : : " + Clobbers + "\"memory\");\n";
  if (Frame)
    Result += Frame->Destination + " = " +
              renderX86LinuxEntry(A, Frame->Register, Frame->Bytes) + ";\n";
  return Result;
}

std::string renderX86LinuxEntry(Arch A, uint64_t Register, uint16_t Bytes) {
  const auto Carrier = x86LinuxEntryCaptureBytes(Bytes);
  if (Carrier != Bytes)
    return std::string(Bytes == 1 ? "(uint8_t)" : "(uint16_t)") +
           renderX86LinuxEntry(A, Register, Carrier);
  if (isX64EntryVector(A, Register, Bytes)) {
    const auto Name = x64GuestEntryName(Register, Bytes);
    return "({ unsigned __int128 __entry; __asm__ volatile(\"movdqu {%%" +
           Name + ", %0|%0, " + Name + "}\" : \"=m\"(__entry) : : \"" + Name +
           "\", \"memory\"); __entry; })";
  }
  if (!isX86EntryGPR(A, Register, Bytes))
    throw std::invalid_argument("invalid x86 Linux entry register");
  // The compiler prologue has already installed the new frame pointer.
  if (Register == x86reg::RBP)
    return std::string(Bytes == 8 ? "(uint64_t)" : "(uint32_t)") +
           "(uintptr_t)__builtin_frame_address(1)";
  // A memory destination cannot overwrite another input still to be saved.
  // Also reserve the source across the capture. A literal register in the
  // template alone lets the allocator park a live C argument there first.
  const auto Name = x64GuestEntryName(Register, Bytes);
  const std::string Prefix = Bytes == 8 ? "({ uint64_t" : "({ uint32_t";
  return Prefix + " __entry; __asm__ volatile(\"mov{" +
         (Bytes == 8 ? "q" : "l") + " %%" + Name + ", %0| %0, " + Name +
         "}\" : \"=m\"(__entry) : : \"" + Name + "\", \"memory\"); __entry; })";
}

namespace {

const char *compilerDispatch(const X86SystemStateNative &Plan,
                             Arch TargetArch) {
  if (Plan.Assembly.Id == Intrinsic::CetIncSsp)
    return "NEVERD_X86_INCSSP";
  if (Plan.Assembly.Id == Intrinsic::CetClrssbsy)
    return "NEVERD_X86_CLRSSBSY_CF";
  if (Plan.Assembly.Id == Intrinsic::CetSetssbsy)
    return "NEVERD_X86_SETSSBSY";
  if (Plan.Assembly.Id == Intrinsic::CetRstorssp ||
      Plan.Assembly.Id == Intrinsic::CetSaveprevssp)
    return "NEVERD_X86_CET_FLAGS";
  if (Plan.Assembly.Id == Intrinsic::X86Skinit)
    return "NEVERD_X86_SKINIT";
  if (Plan.Assembly.Id == Intrinsic::X86WriteMsrNonSerializing)
    return "NEVERD_X86_WRMSRNS";
  if (Plan.Assembly.Id == Intrinsic::X86TlbSync)
    return "NEVERD_X86_TLBSYNC";
  if (Plan.Assembly.Id == Intrinsic::X86InvalidateBroadcast &&
      TargetArch == Arch::X86)
    return "NEVERD_X86_INVLPGB32";
  if (Plan.AdjustRpl)
    return "NEVERD_X86_ARPL";
  if (Plan.Assembly.Id == Intrinsic::X86HistoryReset)
    return "NEVERD_X86_HRESET";
  return TargetArch == Arch::X64 ? "NEVERD_X86_SYSTEM_STATE" : nullptr;
}

bool hasOrderedSystemEffects(const llvm::CallBase &Call) {
  // System effects and instruction-owned conditional writes cannot be reduced
  // to argument-only memory or speculated past the original fault boundary.
  return Call.getMemoryEffects() == llvm::MemoryEffects::unknown() &&
         !Call.hasFnAttr(llvm::Attribute::Speculatable);
}

bool hasSecureLaunchEffects(const llvm::CallBase &Call) {
  return hasOrderedSystemEffects(Call) && Call.doesNotReturn() &&
         Call.hasFnAttr(llvm::Attribute::Convergent) &&
         Call.hasFnAttr(llvm::Attribute::NoDuplicate) &&
         !Call.hasFnAttr(llvm::Attribute::WillReturn) &&
         !Call.hasFnAttr(llvm::Attribute::NoSync) &&
         !Call.hasFnAttr(llvm::Attribute::NoFree) &&
         !Call.hasFnAttr(llvm::Attribute::NoCallback);
}

std::string unsignedType(uint16_t Bytes) {
  if (Bytes > 16)
    return "unsigned _BitInt(" + std::to_string(8 * Bytes) + ")";
  return Bytes == 16 ? "__uint128_t"
                     : "uint" + std::to_string(8 * Bytes) + "_t";
}

std::string gnuConstraint(const std::string &Text) {
  if (Text == "{ax}")
    return "a";
  if (Text == "{bx}")
    return "b";
  if (Text == "={ax}")
    return "=a";
  if (Text == "={bx}")
    return "=b";
  if (Text == "={dx}")
    return "=d";
  if (Text == "={si}")
    return "=S";
  if (Text == "={di}")
    return "=D";
  if (Text == "{cx}")
    return "c";
  if (Text == "={cx}")
    return "=c";
  if (Text == "{dx}")
    return "d";
  if (Text == "{si}")
    return "S";
  if (Text == "{di}")
    return "D";
  return Text;
}

std::string gnuText(const std::string &Text) {
  std::string Result;
  for (size_t I = 0; I < Text.size(); ++I) {
    if (Text.compare(I, 2, "$$") == 0) {
      Result += '$';
      ++I;
      continue;
    }
    if (Text.compare(I, 6, "${0:c}") == 0 ||
        Text.compare(I, 6, "${1:c}") == 0) {
      Result += "%c";
      Result += Text[I + 2];
      I += 5;
      continue;
    }
    if (Text.compare(I, 2, "${") == 0 && I + 5 < Text.size() &&
        Text[I + 3] == ':' && (Text[I + 4] == 'w' || Text[I + 4] == 'k') &&
        Text[I + 5] == '}') {
      Result += '%';
      Result += Text[I + 4];
      Result += Text[I + 2];
      I += 5;
      continue;
    }
    const char C = Text[I];
    if (C == '$')
      Result += '%';
    else if (C == '%')
      Result += "%%";
    else if (C == '\n')
      Result += "\\n";
    else if (C == '\t')
      Result += "\\t";
    else
      Result += C;
  }
  return Result;
}

std::string renderAsm(const X86SystemStateAsm &P,
                      const std::vector<std::string> &Outputs,
                      const std::vector<std::string> &Inputs) {
  if (Outputs.size() != P.OutputBytes.size() ||
      Inputs.size() != P.InputBytes.size())
    throw std::invalid_argument("invalid system assembly operand count");
  const auto Kind = x86SystemStateContract(P.Id).Kind;
  const bool LongGuest =
      Kind == X86SystemStateKind::GuestCall && P.OutputBytes.size() == 8;
  const bool Far = Kind == X86SystemStateKind::FarCall;
  const bool MemoryCall = Far && P.Id != Intrinsic::X86FarCallImmediate32;
  std::string Text;
  if (Far)
    Text = "{ uint8_t __neverd_carry; ";
  if (LongGuest)
    Text = "{ register uint64_t __neverd_r8 __asm__(\"r8\"); "
           "register uint64_t __neverd_r10 __asm__(\"r10\"); ";
  std::string Template = gnuText(P.Text);
  // Model the far pointer as one m16:16 or m16:32 memory operand. Do
  // not reserve a register just to address a static BIOS call table.
  if (MemoryCall) {
    const std::string Operand = "%" + std::to_string(Outputs.size());
    Template.replace(Template.size() - Operand.size() - 2, Operand.size() + 2,
                     Operand);
  }
  Text += "__asm__ volatile(\"" + Template;
  // Six GPRs already carry BIOS results. A scalar stack slot for carry
  // avoids allocating yet another register for an aggregate field at -O0.
  if (Far)
    Text += "\\n\\tsetc %" + std::to_string(Outputs.size() - 1);
  Text += "\" : ";
  for (size_t I = 0; I < Outputs.size(); ++I) {
    if (I)
      Text += ", ";
    if (Far && I + 1 == Outputs.size())
      Text += "\"=m\"(__neverd_carry)";
    else if (LongGuest && I >= 6)
      Text += I == 6 ? "\"=r\"(__neverd_r8)" : "\"=r\"(__neverd_r10)";
    else
      Text += "\"" + gnuConstraint(P.OutputConstraints[I]) + "\"(" +
              Outputs[I] + ")";
  }
  Text += " : ";
  for (size_t I = 0; I < Inputs.size(); ++I) {
    if (I)
      Text += ", ";
    if (MemoryCall && I == 0) {
      const unsigned Bytes = x86SystemStateMemoryBytes(P.Id, 0);
      Text += "\"m\"(*(const unsigned char (*)[" + std::to_string(Bytes) +
              "])(uintptr_t)(" + Inputs[0] + "))";
      continue;
    }
    Text += "\"" + gnuConstraint(P.InputConstraints[I]) + "\"((" +
            unsignedType(P.InputBytes[I]) + ")(" + Inputs[I] + "))";
  }
  Text += " : ";
  if (P.ChangesFlags)
    Text += "\"cc\", ";
  if (Kind == X86SystemStateKind::LoadCS && P.Text.starts_with("# ljmp"))
    Text += "\"rax\", ";
  Text += "\"memory\");";
  if (Far)
    Text += " " + Outputs.back() + " = __neverd_carry; }";
  if (LongGuest)
    Text += " " + Outputs[6] + " = __neverd_r8; " + Outputs[7] +
            " = __neverd_r10; }";
  if (Kind == X86SystemStateKind::SecureLaunch ||
      Kind == X86SystemStateKind::FarJump)
    Text += " __builtin_unreachable();";
  return Text;
}

std::string nativeBody(const X86SystemStateNative &Plan,
                       const std::vector<std::string> &Arguments,
                       const std::vector<std::string> &Outputs) {
  const auto Id = Plan.Assembly.Id;
  std::string Text = Outputs.empty() ? "" : Outputs[0] + " = ";
  Text += Plan.Builtin + "(";
  for (size_t I = 0; I < Arguments.size(); ++I) {
    if (I)
      Text += ", ";
    std::string Type = unsignedType(Plan.InputBytes[I]);
    if (isX86SystemStateAddressArgument(Id, I) && !Plan.AddressBits)
      Type = (Id == Intrinsic::X86ReadMsrList && I == 1) ||
                     Id == Intrinsic::Clzero ||
                     x86SystemStateContract(Id).Kind ==
                         X86SystemStateKind::ShadowTokenCarry ||
                     Id == Intrinsic::X86AdjustRplMemory
                 ? "void *"
                 : "const void *";
    Text += "(" + Type + ")(" + Arguments[I] + ")";
  }
  if (Plan.Assembly.OutputBytes.size() == 2)
    Text += ", &(" + Outputs[1] + ")";
  return Text + ");";
}

std::string renderInstruction(const X86SystemStateAsm &Plan, Arch TargetArch,
                              uint16_t Width, NdMemoryAddressSpace Space,
                              const std::vector<std::string> &Outputs,
                              const std::vector<std::string> &Inputs) {
  const auto Assembly = renderAsm(Plan, Outputs, Inputs);
  const auto Native = x86SystemStateNative(Plan.Id, TargetArch, Width, Space);
  const auto *Dispatch =
      Native ? compilerDispatch(*Native, TargetArch) : nullptr;
  if (!Dispatch)
    return Assembly;
  auto Arguments = Inputs;
  if (Native->PackMsr)
    Arguments = {Inputs[0], "((uint64_t)(uint32_t)(" + Inputs[1] +
                                ") | ((uint64_t)(uint32_t)(" + Inputs[2] +
                                ") << 32))"};
  if (Native->AddressBits) {
    Arguments.push_back(std::to_string(Native->AddressBits));
    Arguments.push_back(std::to_string(Native->SegmentPrefix));
  }
  if (Native->DescriptorQuery)
    Arguments.push_back("0");
  return std::string(Dispatch) + "(({ " +
         nativeBody(*Native, Arguments, Outputs) + " }), ({ " + Assembly +
         " }));";
}

bool matchesReturn(const llvm::CallBase &Call, const X86SystemStateAsm &P) {
  const auto *T = Call.getType();
  if (P.OutputBytes.empty())
    return T->isVoidTy();
  if (P.OutputBytes.size() == 1)
    return T->isIntegerTy(8 * P.OutputBytes[0]);
  const auto *S = llvm::dyn_cast<llvm::StructType>(T);
  if (!S || !S->isLiteral() || S->isPacked() ||
      S->getNumElements() != P.OutputBytes.size())
    return false;
  for (unsigned I = 0; I < P.OutputBytes.size(); ++I)
    if (!S->getElementType(I)->isIntegerTy(8 * P.OutputBytes[I]))
      return false;
  return true;
}

std::string locals(const X86SystemStateAsm &P,
                   std::vector<std::string> &Names) {
  std::string Text;
  for (size_t I = 0; I < P.OutputBytes.size(); ++I) {
    Names.push_back("__neverd_system_" + std::to_string(I));
    Text += unsignedType(P.OutputBytes[I]) + " " + Names.back() + "; ";
  }
  return Text;
}

std::string renderMsrExpression(Arch TargetArch, const HighExpr &E,
                                const std::vector<std::string> &Arguments) {
  if (E.Operands.size() < 2 || E.Operands.size() > 3 ||
      Arguments.size() != E.Operands.size())
    throw std::invalid_argument("invalid HighC MSR argument count");
  const auto IsScalar = [](const HighExpr *V) {
    return V && V->Type &&
           (V->Type->Kind == NdTypeKind::Int ||
            V->Type->Kind == NdTypeKind::Ptr);
  };
  const auto IsConst = [](const HighExpr *V) {
    return V && V->Kind == ExprKind::Const && V->Type &&
           V->Type->Kind == NdTypeKind::Int;
  };
  const auto *Kind = E.Operands[0].get();
  const auto *Selector = E.Operands[1].get();
  const auto *Value = E.Operands.size() == 3 ? E.Operands[2].get() : nullptr;
  const X86MsrAccessIntrinsicShape Shape = {
      .TargetArch = TargetArch,
      .MemoryOrdering = E.MemoryOrdering,
      .MemoryAddressSpace = E.MemoryAddressSpace,
      .NumInputs = static_cast<uint8_t>(1 + E.Operands.size()),
      .IntrinsicIdIsConst = E.Kind == ExprKind::Call &&
                            E.IntrinsicOutputs.empty() && !E.IsIndirectCall &&
                            !E.IndirectTarget && !E.SourceCallHint &&
                            !E.DoesNotReturn,
      .IntrinsicIdSize = 2,
      .OutputIsWritableScalar = IsScalar(&E),
      .OutputSize = E.Type ? E.Type->Size : uint16_t{0},
      .KindIsConst = IsConst(Kind),
      .Kind = Kind ? Kind->ConstVal : 0,
      .KindSize = Kind && Kind->Type ? Kind->Type->Size : uint16_t{0},
      .SelectorIsScalar = IsScalar(Selector),
      .SelectorIsConst = IsConst(Selector),
      .SelectorSize =
          Selector && Selector->Type ? Selector->Type->Size : uint16_t{0},
      .ValueIsScalar = IsScalar(Value),
      .ValueSize = Value && Value->Type ? Value->Type->Size : uint16_t{0},
  };
  if (TargetArch != Arch::X64 ||
      !intrinsicX86MsrAccessShapeIsValid(E.IntrinsicId, Shape))
    throw std::invalid_argument("invalid HighC MSR operand/output contract");
  const auto P =
      x86MsrAccessAsm(static_cast<X86MsrAccessKind>(Shape.Kind), TargetArch);
  std::vector<std::string> Outputs;
  std::string Text = "({ " + locals(*P, Outputs);
  Text += renderAsm(*P, Outputs, {Arguments.begin() + 1, Arguments.end()});
  if (!Outputs.empty()) {
    Text += E.Type->Kind == NdTypeKind::Ptr ? " (void *)(uintptr_t)" : " ";
    Text += Outputs[0] + ";";
  }
  return Text + " })";
}

std::string renderMsrCall(Arch TargetArch, const llvm::CallInst &Call,
                          const llvm::InlineAsm &Asm, const std::string &Result,
                          bool ResultLive,
                          const std::vector<std::string> &Arguments) {
  for (unsigned I = 0; I < static_cast<unsigned>(X86MsrAccessKind::Count);
       ++I) {
    const auto Kind = static_cast<X86MsrAccessKind>(I);
    const auto P = x86MsrAccessAsm(Kind, TargetArch);
    if (!P || P->Text != Asm.getAsmString() ||
        P->Constraints != Asm.getConstraintString() || !Asm.hasSideEffects() ||
        Asm.isAlignStack() || Asm.canThrow() ||
        Asm.getDialect() != llvm::InlineAsm::AD_ATT ||
        Asm.getFunctionType()->isVarArg() || Call.getNumOperandBundles() ||
        Call.onlyReadsMemory() || Call.onlyWritesMemory() ||
        Call.doesNotReturn() || Call.arg_size() != P->InputBytes.size() ||
        Arguments.size() != Call.arg_size() || !matchesReturn(Call, *P))
      continue;
    bool Types = true;
    for (size_t A = 0; A < P->InputBytes.size(); ++A)
      Types &=
          Call.getArgOperand(A)->getType()->isIntegerTy(8 * P->InputBytes[A]);
    if (!Types || (x86MsrAccessHasImmediateSelector(Kind) &&
                   !llvm::isa<llvm::ConstantInt>(Call.getArgOperand(0))))
      continue;
    if (P->OutputBytes.empty())
      return renderAsm(*P, {}, Arguments) + '\n';
    if (ResultLive) {
      if (Result.empty())
        throw std::invalid_argument("MSR result has no C identity");
      return renderAsm(*P, {Result}, Arguments) + '\n';
    }
    std::vector<std::string> Outputs;
    std::string Text = "{ " + locals(*P, Outputs);
    return Text + renderAsm(*P, Outputs, Arguments) + " }\n";
  }
  throw std::invalid_argument("unsupported x86 MSR inline assembly contract");
}

} // namespace

std::string renderX86MonitorWait(Intrinsic Id, Arch TargetArch,
                                 const std::vector<std::string> &Arguments) {
  const bool Monitor = Id == Intrinsic::Monitor || Id == Intrinsic::Monitorx;
  if ((!Monitor && Id != Intrinsic::Mwait && Id != Intrinsic::Mwaitx) ||
      Arguments.size() != (Id == Intrinsic::Mwait ? 2u : 3u))
    throw std::invalid_argument("invalid x86 monitor or wait arguments");
  const char *Type =
      Monitor && TargetArch == Arch::X64 ? "uint64_t" : "uint32_t";
  std::string Text = std::string("__asm__ volatile(\"") +
                     intrinsicAsmMnemonic(Id) + "\" :: \"a\"((" + Type + ")(" +
                     Arguments[0] + ")), \"c\"((uint32_t)(" + Arguments[1] +
                     "))";
  if (Arguments.size() == 3)
    Text += std::string(Monitor ? ", \"d\"" : ", \"b\"") + "((uint32_t)(" +
            Arguments[2] + "))";
  return Text + " : \"memory\");\n";
}

std::string renderX86Pkru(Intrinsic Id, const std::vector<std::string> &Args) {
  // Unlike the one-argument compiler builtin, keep the instruction's
  // checked inputs even when a caller supplies a nonzero reserved value.
  if (Id == Intrinsic::Rdpkru && Args.size() == 1)
    return "({ uint32_t __neverd_pkru; __asm__ volatile(\"rdpkru\" : "
           "\"=a\"(__neverd_pkru) : \"c\"((uint32_t)(" +
           Args[0] + ")) : \"edx\", \"memory\"); __neverd_pkru; })";
  if (Id == Intrinsic::Wrpkru && Args.size() == 3)
    return "__asm__ volatile(\"wrpkru\" :: \"a\"((uint32_t)(" + Args[0] +
           ")), \"c\"((uint32_t)(" + Args[1] + ")), \"d\"((uint32_t)(" +
           Args[2] + ")) : \"memory\")";
  throw std::invalid_argument("invalid x86 PKRU operands");
}

std::string renderX86Xsetbv(const std::string &Selector, const std::string &Low,
                            const std::string &High) {
  return "__asm__ volatile(\"xsetbv\" :: \"c\"((uint32_t)(" + Selector +
         ")), \"a\"((uint32_t)(" + Low + ")), \"d\"((uint32_t)(" + High +
         ")) : \"memory\");\n";
}

std::string
renderX86SystemStateExpression(Arch TargetArch, const HighExpr &Expression,
                               const std::vector<std::string> &Arguments,
                               bool MsvcIntrinsics, bool &HasCIntrinsics) {
  const auto Id = Expression.IntrinsicId;
  if (Id == Intrinsic::X86MsrAccess)
    return renderMsrExpression(TargetArch, Expression, Arguments);
  const auto C = x86SystemStateContract(Id);
  X86SystemStateShape Shape;
  Shape.TargetArch = TargetArch;
  Shape.ValidId = Expression.Kind == ExprKind::Call &&
                  Expression.IntrinsicOutputs.empty() &&
                  !Expression.IsIndirectCall && !Expression.IndirectTarget &&
                  !Expression.SourceCallHint &&
                  (!Expression.DoesNotReturn ||
                   C.Kind == X86SystemStateKind::SecureLaunch ||
                   C.Kind == X86SystemStateKind::FarJump) &&
                  Expression.Operands.size() == Arguments.size();
  Shape.WritableOutput = true;
  Shape.OutputSize = Expression.Type ? Expression.Type->Size : 0;
  Shape.Arguments = Expression.Operands.size();
  Shape.MemoryOrdering = Expression.MemoryOrdering;
  Shape.MemoryAddressSpace = Expression.MemoryAddressSpace;
  for (size_t I = 0; I < Shape.Arguments && I < Shape.InputSizes.size(); ++I) {
    const auto &E = Expression.Operands[I];
    Shape.ScalarInputs[I] =
        E && E->Type &&
        (E->Type->Kind == NdTypeKind::Int || E->Type->Kind == NdTypeKind::Ptr);
    Shape.InputSizes[I] = E && E->Type ? E->Type->Size : 0;
    if (isX86SystemStateAddressArgument(Id, I) && E && E->Type &&
        E->Type->Kind == NdTypeKind::Ptr)
      Shape.InputSizes[I] = 8;
  }
  if (Id == Intrinsic::X86SegmentedBlockMemory &&
      !Expression.Operands.empty()) {
    const auto *Selector = Expression.Operands[0].get();
    if (Selector && Selector->Kind == ExprKind::Const && Selector->Type &&
        Selector->Type->Kind == NdTypeKind::Int && Selector->Type->Size == 2 &&
        Selector->ConstVal <= UINT16_MAX)
      Shape.SegmentedBlockSelector = static_cast<uint16_t>(Selector->ConstVal);
  }
  if (x86RegisterExchange(Id) && !Expression.Operands.empty()) {
    const auto *Mask = Expression.Operands.back().get();
    if (Mask && Mask->Kind == ExprKind::Const && Mask->Type &&
        Mask->Type->Kind == NdTypeKind::Int && Mask->Type->Size == 1 &&
        Mask->ConstVal <= UINT8_MAX)
      Shape.ExchangeMask = static_cast<uint16_t>(Mask->ConstVal);
  }
  if ((Id == Intrinsic::X86LoadCS || Id == Intrinsic::X86FarCallImmediate32) &&
      !Expression.Operands.empty() && Expression.Operands.front() &&
      Expression.Operands.front()->Kind == ExprKind::Const)
    Shape.FarImmediate = Expression.Operands.front()->ConstVal;
  if (Id == Intrinsic::Xabort && Expression.Operands.size() == 1) {
    const auto *Code = Expression.Operands[0].get();
    if (Code && Code->Kind == ExprKind::Const && Code->Type &&
        Code->Type->Kind == NdTypeKind::Int && Code->Type->Size == 1 &&
        Code->ConstVal <= UINT8_MAX)
      Shape.TransactionAbortCode = static_cast<uint8_t>(Code->ConstVal);
  }
  if (!x86SystemStateShapeIsValid(Id, Shape))
    throw std::invalid_argument("invalid x86 system expression contract");
  HasCIntrinsics |=
      x86SystemStateUsesCHeader(Id, Shape.MemoryAddressSpace, MsvcIntrinsics);
  if (Id == Intrinsic::Xabort) {
    return "_xabort(" + std::to_string(*Shape.TransactionAbortCode) + ")";
  }
  // Preserve the established MSVC spelling after the shared admission check.
  // These compiler intrinsics own the actual shadow-stack access; segmented
  // operands instead need the explicit assembly contract below.
  if (MsvcIntrinsics && C.Kind == X86SystemStateKind::ShadowWrite &&
      Shape.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
    const auto Width = x86SystemStateWidth(Id, Shape);
    return "_" + std::string(C.Mnemonic) + (Width == 8 ? "q" : "d") + "((" +
           unsignedType(Width) + ")(" + Arguments[1] +
           "), (void *)(uintptr_t)(" + Arguments[0] + "))";
  }
  const auto P =
      x86SystemStateAsm(Id, TargetArch, x86SystemStateWidth(Id, Shape),
                        Shape.MemoryAddressSpace, Shape.selector());
  if (!P)
    throw std::invalid_argument("unsupported x86 system assembly contract");
  std::vector<std::string> Outputs;
  std::string Text = "({ " + locals(*P, Outputs);
  std::vector<std::string> NativeArguments =
      C.Kind == X86SystemStateKind::SegmentedBlock
          ? std::vector<std::string>(Arguments.begin() + 1, Arguments.end())
          : Arguments;
  if (Id == Intrinsic::X86FarCallImmediate32) {
    const uint64_t Far = *Shape.FarImmediate;
    NativeArguments.front() = std::to_string(static_cast<uint32_t>(Far));
    NativeArguments.insert(NativeArguments.begin(), std::to_string(Far >> 32));
  }
  if (Shape.ExchangeMask)
    NativeArguments.pop_back();
  else if (C.Kind == X86SystemStateKind::GuestCall && TargetArch == Arch::X64) {
    Text += "__uint128_t __neverd_pair = " + Arguments.back() + "; ";
    NativeArguments.back() = "__neverd_pair";
    NativeArguments.push_back("__neverd_pair >> 64");
  }
  Text += renderInstruction(*P, TargetArch, x86SystemStateWidth(Id, Shape),
                            Shape.MemoryAddressSpace, Outputs, NativeArguments);
  if (Outputs.size() == 1)
    Text += " " + Outputs[0] + ";";
  else if (Outputs.size() == 2) {
    std::string Value = Outputs[0];
    if (C.Kind == X86SystemStateKind::AccessRights)
      Value = "(" + Outputs[1] + " ? " + Value + " : 0)";
    const auto Wide = unsignedType(Shape.OutputSize);
    Text += " (" + Wide + ")" + Value + " | ((" + Wide + ")" + Outputs[1] +
            " << " + std::to_string(8 * P->OutputBytes[0]) + ");";
  } else if (Outputs.size() > 2) {
    const auto Wide = unsignedType(Shape.OutputSize);
    unsigned Shift = 0;
    for (size_t I = 0; I < Outputs.size(); ++I) {
      Text += (I ? " | ((" : " ((") + Wide + ")" + Outputs[I] + " << " +
              std::to_string(Shift) + ")";
      Shift += 8 * P->OutputBytes[I];
    }
    Text += ";";
  }
  return Text + " })";
}

std::optional<uint64_t> x86LinuxEntryRegister(Arch TargetArch,
                                              const llvm::CallInst &Call) {
  const auto *Asm = llvm::dyn_cast<llvm::InlineAsm>(Call.getCalledOperand());
  if (Asm && Asm->getAsmString() == X64GuestEntryAsm) {
    if ((TargetArch == Arch::X64 || TargetArch == Arch::X86) &&
        Asm->hasSideEffects() && !Asm->canThrow() && !Asm->isAlignStack() &&
        Asm->getDialect() == llvm::InlineAsm::AD_ATT && Call.arg_empty() &&
        Call.getType()->isIntegerTy() && !Call.getNumOperandBundles() &&
        !Call.doesNotReturn()) {
      const auto Bytes = Call.getType()->getIntegerBitWidth() / 8;
      const auto Names = [&](uint64_t Register) {
        return Asm->getConstraintString() ==
               x64GuestEntryConstraint(Register, Bytes);
      };
      for (uint64_t Register = x86reg::RAX; Register <= x86reg::R15;
           Register += 8)
        if (isX86EntryGPR(TargetArch, Register, Bytes) && Names(Register))
          return Register;
      for (unsigned I = 0; I < X64EntryVectors; ++I)
        if (const uint64_t Register = x86reg::vectorReg(I);
            isX64EntryVector(TargetArch, Register, Bytes) && Names(Register))
          return Register;
    }
    throw std::invalid_argument("invalid x86 guest entry capture");
  }
  return std::nullopt;
}

std::optional<std::string>
renderX86SystemStateCall(Arch TargetArch, const llvm::CallInst &Call,
                         const std::string &Result, bool ResultLive,
                         const std::vector<std::string> &Arguments) {
  const auto *Asm = llvm::dyn_cast<llvm::InlineAsm>(Call.getCalledOperand());
  if (Asm && Asm->getAsmString() == X64LinuxBootAsm &&
      Asm->getConstraintString() == X64LinuxBootConstraints) {
    if (TargetArch == Arch::X64 && Asm->hasSideEffects() && !Asm->canThrow() &&
        !Asm->isAlignStack() && Asm->getDialect() == llvm::InlineAsm::AD_ATT &&
        !Call.getNumOperandBundles() && Call.doesNotReturn() &&
        Call.arg_size() == 2 && Call.getType()->isVoidTy() &&
        llvm::isa_and_nonnull<llvm::UnreachableInst>(Call.getNextNode())) {
      auto *Target = llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(0));
      auto *Params = llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(1));
      if (Target && Params && Target->getBitWidth() == 64 &&
          Params->getBitWidth() == 64 && Target->getZExtValue() <= UINT32_MAX &&
          Params->getZExtValue() <= UINT32_MAX)
        return renderX64LinuxBootJump(Target->getZExtValue(),
                                      Params->getZExtValue());
    }
    throw std::invalid_argument("invalid x86 physical boot jump");
  }
  if (const auto Register = x86LinuxEntryRegister(TargetArch, Call)) {
    if (Call.getFunction()->hasFnAttribute(WindowsStartupAttribute))
      return ResultLive ? Result + " = " +
                              c_stub::startupValue(
                                  TargetArch, *Register,
                                  Call.getType()->getIntegerBitWidth() / 8) +
                              ";\n"
                        : std::string();
    return (ResultLive ? Result + " = " : "") +
           renderX86LinuxEntry(TargetArch, *Register,
                               Call.getType()->getIntegerBitWidth() / 8) +
           ";\n";
  }
  if (Asm && llvm::StringRef(Asm->getAsmString()).starts_with("# x86 MSR: "))
    return renderMsrCall(TargetArch, Call, *Asm, Result, ResultLive, Arguments);
  if (!Asm || (TargetArch != Arch::X86 && TargetArch != Arch::X64))
    return {};
  // A bare side-effecting SERIALIZE is also valid input IR. It has no
  // operand, result or compiler memory clobber. Leave that spelling to the
  // operand-free asm renderer rather than claiming the lifted contract.
  if (Asm->getAsmString() == intrinsicAsmMnemonic(Intrinsic::X86Serialize) &&
      Asm->getConstraintString().empty() && Asm->hasSideEffects() &&
      !Asm->isAlignStack() && !Asm->canThrow() &&
      Asm->getDialect() == llvm::InlineAsm::AD_ATT &&
      Call.getType()->isVoidTy() && Call.arg_empty() && Arguments.empty() &&
      !Call.getFunctionType()->isVarArg() && !Call.getNumOperandBundles() &&
      !Call.doesNotReturn() && hasOrderedSystemEffects(Call))
    return {};
  for (auto Id : {Intrinsic::Monitor, Intrinsic::Monitorx, Intrinsic::Mwait,
                  Intrinsic::Mwaitx}) {
    if (Asm->getAsmString() != intrinsicAsmMnemonic(Id))
      continue;
    const bool Monitor = Id == Intrinsic::Monitor || Id == Intrinsic::Monitorx;
    const auto *Constraints = Monitor ? "{rax},{ecx},{edx},~{memory}"
                              : Id == Intrinsic::Mwait
                                  ? "{eax},{ecx},~{memory}"
                                  : "{eax},{ecx},{ebx},~{memory}";
    if (Asm->getConstraintString() != Constraints || !Asm->hasSideEffects() ||
        Asm->isAlignStack() || Asm->canThrow() ||
        Asm->getDialect() != llvm::InlineAsm::AD_ATT ||
        !Call.getType()->isVoidTy() || !hasOrderedSystemEffects(Call) ||
        Call.getNumOperandBundles() || Call.doesNotReturn() ||
        Call.arg_size() != Arguments.size())
      throw std::invalid_argument("invalid x86 monitor or wait contract");
    for (unsigned I = 0; I < Arguments.size(); ++I)
      if (!Call.getArgOperand(I)->getType()->isIntegerTy(
              I == 0 && Monitor && TargetArch == Arch::X64 ? 64 : 32))
        throw std::invalid_argument("invalid x86 monitor or wait operand");
    return renderX86MonitorWait(Id, TargetArch, Arguments);
  }
  if (Asm->getAsmString() == "rdpkru" || Asm->getAsmString() == "wrpkru") {
    const bool Read = Asm->getAsmString() == "rdpkru";
    if (Asm->getConstraintString() !=
            (Read ? X86ReadPkruConstraints : X86WritePkruConstraints) ||
        !Asm->hasSideEffects() || Asm->isAlignStack() || Asm->canThrow() ||
        Asm->getDialect() != llvm::InlineAsm::AD_ATT ||
        !(Read ? Call.getType()->isIntegerTy(32)
               : Call.getType()->isVoidTy()) ||
        !hasOrderedSystemEffects(Call) || Call.getNumOperandBundles() ||
        Call.doesNotReturn() || Call.getFunctionType()->isVarArg() ||
        Call.arg_size() != Arguments.size() ||
        !llvm::all_of(Call.args(), [](const llvm::Use &U) {
          return U->getType()->isIntegerTy(32);
        }))
      throw std::invalid_argument("invalid x86 PKRU completion contract");
    return (Read && ResultLive ? Result + " = " : "") +
           renderX86Pkru(Read ? Intrinsic::Rdpkru : Intrinsic::Wrpkru,
                         Arguments) +
           ";\n";
  }
  if (Asm->getAsmString() == "xsetbv") {
    if (Asm->getConstraintString() != "{ecx},{eax},{edx},~{memory}" ||
        !Asm->hasSideEffects() || Asm->isAlignStack() || Asm->canThrow() ||
        Asm->getDialect() != llvm::InlineAsm::AD_ATT ||
        !Call.getType()->isVoidTy() || !hasOrderedSystemEffects(Call) ||
        Call.getNumOperandBundles() || Call.doesNotReturn() ||
        Call.arg_size() != 3 || Arguments.size() != 3 ||
        !llvm::all_of(Call.args(), [](const llvm::Use &U) {
          return U->getType()->isIntegerTy(32);
        }))
      throw std::invalid_argument("invalid x86 XSETBV completion contract");
    return renderX86Xsetbv(Arguments[0], Arguments[1], Arguments[2]);
  }
  const Intrinsic Inventory[] = {
#define NEVERD_X86_SYSTEM_STATE(Id, ...) Intrinsic::Id,
#define NEVERD_X86_EXISTING_SYSTEM_STATE NEVERD_X86_SYSTEM_STATE
#define NEVERD_X86_APPENDED_SYSTEM_STATE NEVERD_X86_SYSTEM_STATE
#include "neverd/ir/intrinsics/X86/X86SystemState.def"
#undef NEVERD_X86_APPENDED_SYSTEM_STATE
#undef NEVERD_X86_EXISTING_SYSTEM_STATE
#undef NEVERD_X86_SYSTEM_STATE
  };
  bool Known = false;
  auto Mnemonic = llvm::StringRef(Asm->getAsmString()).split('\n').first;
  if (Mnemonic.starts_with("fs ") || Mnemonic.starts_with("gs "))
    Mnemonic = Mnemonic.drop_front(3);
  if (Mnemonic.starts_with("addr32 "))
    Mnemonic = Mnemonic.drop_front(7);
  Mnemonic = Mnemonic.split(' ').first;
  for (const auto Id : Inventory) {
    const auto C = x86SystemStateContract(Id);
    const bool Segmented = C.Kind == X86SystemStateKind::SegmentedBlock;
    const bool Locked = C.Kind == X86SystemStateKind::LockedLogic ||
                        C.Kind == X86SystemStateKind::LockedBit;
    const bool Save =
        C.Kind == X86SystemStateKind::ShadowSave &&
        llvm::StringRef(Asm->getAsmString()).starts_with("# saveprevssp\n");
    const bool ReloadCS =
        C.Kind == X86SystemStateKind::LoadCS &&
        llvm::StringRef(Asm->getAsmString()).starts_with("# ljmp\n");
    if (!Save && !ReloadCS &&
        !(Segmented &&
          llvm::StringRef(Asm->getAsmString()).starts_with(C.Mnemonic)) &&
        !(Locked &&
          llvm::StringRef(Asm->getAsmString()).starts_with(C.Mnemonic)) &&
        Mnemonic != C.Mnemonic &&
        !((C.Kind == X86SystemStateKind::ShadowWrite ||
           C.Kind == X86SystemStateKind::ShadowAdvance) &&
          (Mnemonic == std::string(C.Mnemonic) + "d" ||
           Mnemonic == std::string(C.Mnemonic) + "q")))
      continue;
    Known = true;
    std::vector<uint16_t> Widths = {0, 1, 2, 4, 8, 16};
    if (C.Kind == X86SystemStateKind::GuestCall ||
        C.Kind == X86SystemStateKind::FarCall)
      Widths = {uint16_t(TargetArch == Arch::X64 ? 64 : 32)};
    if (Segmented) {
      Widths.clear();
      for (uint16_t S = 0; S < X86SegmentedBlockSelectorLimit; ++S)
        if (x86SegmentedBlockSelectorIsValid(S))
          Widths.push_back(S);
    }
    for (uint16_t Width : Widths)
      for (const auto Space :
           {NdMemoryAddressSpace::Default, NdMemoryAddressSpace::X86FS,
            NdMemoryAddressSpace::X86GS}) {
        auto P = x86SystemStateAsm(Id, TargetArch, Segmented ? 0 : Width, Space,
                                   Segmented ? std::optional<uint16_t>(Width)
                                             : std::nullopt);
        if (P && P->Text == Asm->getAsmString() && x86RegisterExchange(Id) &&
            Call.arg_size() < P->InputBytes.size()) {
          const auto &Masks = Id == Intrinsic::X86FarCall32
                                  ? X86FarInputMasks
                                  : X86GuestInputMasks;
          for (auto Mask : Masks) {
            auto Candidate =
                x86SystemStateAsm(Id, TargetArch, Width, Space, Mask);
            if (Candidate &&
                Candidate->Constraints == Asm->getConstraintString()) {
              P = std::move(Candidate);
              break;
            }
          }
        }
        if (!P || P->Text != Asm->getAsmString() ||
            P->Constraints != Asm->getConstraintString() ||
            !Asm->hasSideEffects() || Asm->isAlignStack() || Asm->canThrow() ||
            Asm->getDialect() != llvm::InlineAsm::AD_ATT ||
            Call.getNumOperandBundles() || Call.onlyReadsMemory() ||
            Call.onlyWritesMemory() ||
            ((C.Kind == X86SystemStateKind::SecureLaunch ||
              C.Kind == X86SystemStateKind::FarJump)
                 ? !hasSecureLaunchEffects(Call)
                 : Call.doesNotReturn()) ||
            Call.getFunctionType()->isVarArg() ||
            Call.arg_size() != P->InputBytes.size() ||
            Arguments.size() != Call.arg_size() || !matchesReturn(Call, *P))
          continue;
        bool Types = true;
        for (size_t I = 0; I < P->InputBytes.size(); ++I) {
          const auto *T = Call.getArgOperand(I)->getType();
          if (isX86SystemStateAddressArgument(Id, I) &&
              (I != C.MemoryArgument || Space == NdMemoryAddressSpace::Default))
            Types &= T->isPointerTy() && T->getPointerAddressSpace() == 0;
          else
            Types &= T->isIntegerTy(8 * P->InputBytes[I]);
        }
        if (Id == Intrinsic::Xabort) {
          const auto *Code =
              llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(0));
          if (!Types || !Code || !hasOrderedSystemEffects(Call))
            continue;
          return "_xabort(" + std::to_string(Code->getZExtValue()) + ");\n";
        }
        if (!Types)
          continue;
        if (P->OutputBytes.empty())
          return renderInstruction(*P, TargetArch, Width, Space, {},
                                   Arguments) +
                 '\n';
        if (ResultLive) {
          if (Result.empty())
            throw std::invalid_argument("system result has no C identity");
          std::vector<std::string> Outputs;
          for (size_t I = 0; I < P->OutputBytes.size(); ++I)
            Outputs.push_back(P->OutputBytes.size() == 1
                                  ? Result
                                  : Result + ".field_" + std::to_string(I));
          return renderInstruction(*P, TargetArch, Width, Space, Outputs,
                                   Arguments) +
                 '\n';
        }
        std::vector<std::string> Outputs;
        std::string Text = "{ " + locals(*P, Outputs);
        return Text +
               renderInstruction(*P, TargetArch, Width, Space, Outputs,
                                 Arguments) +
               " }\n";
      }
  }
  if (Known)
    throw std::invalid_argument(
        "unsupported x86 system inline assembly contract");
  return {};
}

bool isX86SystemStateNativeName(llvm::StringRef Name) {
  if (!Name.consume_front("llvm.x86."))
    return false;
  if (Name == "incsspd" || Name == "incsspq" || Name == "rstorssp.cf" ||
      Name == "saveprevssp.cf" || Name == "clrssbsy.cf")
    return true;
  Name = Name.split('.').first;
  Name.consume_back("32");
  for (const auto Id : X86SystemStateNativeInventory)
    if (Id != Intrinsic::CetIncSsp &&
        x86SystemStateContract(Id).Kind !=
            X86SystemStateKind::ShadowTokenCarry &&
        Id != Intrinsic::CetSaveprevssp &&
        Name == x86SystemStateContract(Id).Mnemonic)
      return true;
  return false;
}

std::optional<std::string>
renderX86SystemStateNativeCall(Arch TargetArch, const llvm::CallBase &Call,
                               const std::string &Result, bool ResultLive,
                               const std::vector<std::string> &Arguments) {
  const auto *Callee = Call.getCalledFunction();
  if (!Callee || !isX86SystemStateNativeName(Callee->getName()))
    return {};
  if (Callee->getName() == "llvm.x86.tlbsync") {
    // The compatibility API explicitly selects CPU-only synchronization.
    // A lifted TLBSYNC instead carries its original rAX through control32/64.
    if ((TargetArch != Arch::X86 && TargetArch != Arch::X64) ||
        !Callee->isDeclaration() || Callee->isVarArg() ||
        Call.getCallingConv() != llvm::CallingConv::C ||
        Call.getNumOperandBundles() || !Call.getType()->isVoidTy() ||
        Call.arg_size() || !Arguments.empty() || ResultLive ||
        Call.doesNotReturn() || !hasOrderedSystemEffects(Call))
      throw std::invalid_argument("invalid native TLBSYNC compatibility call");
    const uint16_t Width = TargetArch == Arch::X64 ? 8 : 4;
    const auto Plan = x86SystemStateAsm(Intrinsic::X86TlbSync, TargetArch,
                                        Width, NdMemoryAddressSpace::Default);
    return renderInstruction(*Plan, TargetArch, Width,
                             NdMemoryAddressSpace::Default, {}, {"0"}) +
           '\n';
  }
  std::optional<X86SystemStateNativeAddress> Address;
  const unsigned ControlIndex =
      Callee->getName() == "llvm.x86.arpl.mem.address32" ? 2 : 1;
  if (Callee->getName().ends_with(".address") ||
      Callee->getName().ends_with(".address32")) {
    if (Call.arg_size() < ControlIndex + 2)
      throw std::invalid_argument("native descriptor address has no controls");
    const auto *Bits =
        llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(ControlIndex));
    const auto *Segment =
        llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(ControlIndex + 1));
    if (!Bits || !Segment || !Bits->getType()->isIntegerTy(32) ||
        !Segment->getType()->isIntegerTy(32))
      throw std::invalid_argument(
          "native descriptor address controls must be constant i32");
    Address = X86SystemStateNativeAddress{
        static_cast<unsigned>(Bits->getZExtValue()),
        static_cast<unsigned>(Segment->getZExtValue())};
  }
  for (const auto Id : X86SystemStateNativeInventory)
    for (const uint16_t Width : {0, 2, 4, 8}) {
      const auto P = x86SystemStateNative(
          Id, TargetArch, Width, NdMemoryAddressSpace::Default, Address);
      if (!P || P->LLVMName != Callee->getName())
        continue;
      const auto &Assembly = P->Assembly;
      const auto Count = P->InputBytes.size();
      if (!Callee->isIntrinsic() || Call.getNumOperandBundles() ||
          Call.onlyReadsMemory() || Call.onlyWritesMemory() ||
          ((P->AdjustRpl || Id == Intrinsic::X86HistoryReset ||
            Id == Intrinsic::CetIncSsp || Id == Intrinsic::CetSetssbsy ||
            x86SystemStateContract(Id).Kind ==
                X86SystemStateKind::ShadowTokenCarry ||
            Id == Intrinsic::CetSaveprevssp || Id == Intrinsic::X86TlbSync ||
            Id == Intrinsic::X86InvalidateBroadcast) &&
           (!hasOrderedSystemEffects(Call) ||
            Call.getCallingConv() != llvm::CallingConv::C)) ||
          (x86SystemStateContract(Id).Kind == X86SystemStateKind::SecureLaunch
               ? !hasSecureLaunchEffects(Call)
               : Call.doesNotReturn()) ||
          Call.getFunctionType()->isVarArg() || Call.arg_size() != Count ||
          Arguments.size() != Count || !matchesReturn(Call, Assembly))
        continue;
      bool Valid = true;
      for (size_t I = 0; I < Count; ++I) {
        const auto *T = Call.getArgOperand(I)->getType();
        Valid &= isX86SystemStateAddressArgument(Id, I) && !P->AddressBits
                     ? T->isPointerTy() && T->getPointerAddressSpace() == 0
                     : T->isIntegerTy(8 * P->InputBytes[I]);
      }
      if (Id == Intrinsic::Xabort) {
        const auto *Code =
            llvm::dyn_cast<llvm::ConstantInt>(Call.getArgOperand(0));
        if (!Valid || !Code || !hasOrderedSystemEffects(Call))
          continue;
        return "_xabort(" + std::to_string(Code->getZExtValue()) + ");\n";
      }
      if (!Valid)
        continue;
      if (ResultLive && Result.empty())
        throw std::invalid_argument("native system result has no C identity");
      auto NativeArguments = Arguments;
      auto AsmArguments = Arguments;
      if (P->AddressBits)
        AsmArguments.erase(AsmArguments.begin() + ControlIndex,
                           AsmArguments.begin() + ControlIndex + 2);
      std::string Text = "{ ";
      if (P->PackMsr) {
        // Both halves come from one LLVM operand. Materialize it once before
        // projecting EDX:EAX, including when valueStr inlines an expression.
        Text += "uint64_t __neverd_system_msr = " + Arguments[1] + "; ";
        NativeArguments[1] = "__neverd_system_msr";
        AsmArguments = {Arguments[0], "(uint32_t)__neverd_system_msr",
                        "(uint32_t)(__neverd_system_msr >> 32)"};
      }
      if (P->DescriptorQuery) {
        Text += unsignedType(Assembly.OutputBytes[0]) +
                " __neverd_system_prior = " + Arguments.back() + "; ";
        NativeArguments.back() = "__neverd_system_prior";
        AsmArguments.pop_back();
      }
      std::vector<std::string> Outputs;
      if (!Assembly.OutputBytes.empty()) {
        if (ResultLive) {
          if (Assembly.OutputBytes.size() == 2)
            Outputs = {Result + ".field_0", Result + ".field_1"};
          else
            Outputs.push_back(Result);
        } else
          Text += locals(Assembly, Outputs);
      }
      auto Fallback = renderAsm(Assembly, Outputs, AsmArguments);
      if (P->DescriptorQuery)
        Fallback += " " + Outputs[0] + " = " + Outputs[1] + " ? " + Outputs[0] +
                    " : __neverd_system_prior;";
      const auto *Dispatch = compilerDispatch(*P, TargetArch);
      if (!Dispatch)
        return Text + Fallback + " }\n";
      return Text + Dispatch + "(({ " +
             nativeBody(*P, NativeArguments, Outputs) + " }), ({ " + Fallback +
             " })); }\n";
    }
  throw std::invalid_argument("unsupported native x86 system C contract");
}

} // namespace neverd
