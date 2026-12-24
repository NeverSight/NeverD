//===- InstructionPattern.cpp - Instruction sequence patterns -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Read a pattern over a sequence of instructions, describe a decoded
/// instruction as the pattern reads it, and match one against the other.
///
//===----------------------------------------------------------------------===//

#include "neverd/decode/InstructionPattern.h"

#include "neverd/decode/Limits.h"
#include "neverd/decode/NativeOperands.h"
#include "neverd/support/NumericInput.h"

#include "capstone/capstone.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/MathExtras.h"

#include <string_view>

namespace neverd {
namespace {

llvm::Error failure(const llvm::Twine &Message) {
  return llvm::createStringError(llvm::inconvertibleErrorCode(), Message);
}

/// \p Text in lower case and without its spaces.
std::string squeeze(llvm::StringRef Text) {
  std::string Out;
  for (char C : Text)
    if (!llvm::isSpace(C))
      Out.push_back(llvm::toLower(C));
  return Out;
}

/// The operands of \p Text: its parts at the commas outside brackets,
/// braces and parentheses.
llvm::SmallVector<llvm::StringRef, 4> splitOperands(llvm::StringRef Text) {
  llvm::SmallVector<llvm::StringRef, 4> Out;
  Text = Text.trim();
  if (Text.empty())
    return Out;
  unsigned Depth = 0;
  size_t Start = 0;
  for (size_t N = 0; N <= Text.size(); ++N) {
    const char C = N < Text.size() ? Text[N] : ',';
    if (C == '[' || C == '{' || C == '(') {
      ++Depth;
    } else if ((C == ']' || C == '}' || C == ')') && Depth) {
      --Depth;
    } else if (C == ',' && (!Depth || N == Text.size())) {
      Out.push_back(Text.slice(Start, N).trim());
      Start = N + 1;
    }
  }
  return Out;
}

/// Whether \p Digits is a decimal number of at most \p Most.
bool numberUpTo(llvm::StringRef Digits, unsigned Most) {
  unsigned Value = 0;
  return !Digits.empty() && llvm::all_of(Digits, llvm::isDigit) &&
         !Digits.getAsInteger(10, Value) && Value <= Most;
}

/// The bits of the ARM or AArch64 register \p Name spells, in lower case
/// and without spaces; none where it spells no register. A vector register
/// may carry its arrangement or lane ("v0.16b", "v1.d[1]").
std::optional<unsigned> armRegisterBits(llvm::StringRef Name, Arch A) {
  if (A == Arch::AArch64) {
    if (Name == "sp" || Name == "xzr" || Name == "fp" || Name == "lr")
      return 64;
    if (Name == "wsp" || Name == "wzr")
      return 32;
    const llvm::StringRef Number = Name.drop_front().split('.').first;
    switch (Name.empty() ? '\0' : Name.front()) {
    case 'x':
      return numberUpTo(Number, 30) && !Name.contains('.')
                 ? std::optional<unsigned>(64)
                 : std::nullopt;
    case 'w':
      return numberUpTo(Number, 30) && !Name.contains('.')
                 ? std::optional<unsigned>(32)
                 : std::nullopt;
    case 'v':
    case 'q':
      return numberUpTo(Number, 31) ? std::optional<unsigned>(128)
                                    : std::nullopt;
    case 'd':
      return numberUpTo(Number, 31) ? std::optional<unsigned>(64)
                                    : std::nullopt;
    case 's':
      return numberUpTo(Number, 31) ? std::optional<unsigned>(32)
                                    : std::nullopt;
    case 'h':
      return numberUpTo(Number, 31) ? std::optional<unsigned>(16)
                                    : std::nullopt;
    case 'b':
      return numberUpTo(Number, 31) ? std::optional<unsigned>(8) : std::nullopt;
    default:
      return std::nullopt;
    }
  }
  if (Name == "sp" || Name == "lr" || Name == "pc" || Name == "ip" ||
      Name == "fp" || Name == "sl" || Name == "sb")
    return 32;
  const llvm::StringRef Number = Name.drop_front();
  switch (Name.empty() ? '\0' : Name.front()) {
  case 'r':
    return numberUpTo(Number, 15) ? std::optional<unsigned>(32) : std::nullopt;
  case 's':
    return numberUpTo(Number, 31) ? std::optional<unsigned>(32) : std::nullopt;
  case 'd':
    return numberUpTo(Number, 31) ? std::optional<unsigned>(64) : std::nullopt;
  case 'q':
    return numberUpTo(Number, 15) ? std::optional<unsigned>(128) : std::nullopt;
  default:
    return std::nullopt;
  }
}

uint64_t maskOf(unsigned Bits) {
  return Bits >= 64 ? UINT64_MAX : (uint64_t(1) << Bits) - 1;
}

} // namespace

bool matchesGlob(llvm::StringRef Glob, llvm::StringRef Text) {
  // A '*' takes as little as lets the rest match: on a mismatch the text
  // moves one on from where the last '*' began.
  size_t G = 0, T = 0, Star = llvm::StringRef::npos, Mark = 0;
  while (T < Text.size()) {
    if (G < Glob.size() && (Glob[G] == '?' || Glob[G] == Text[T])) {
      ++G;
      ++T;
    } else if (G < Glob.size() && Glob[G] == '*') {
      Star = G++;
      Mark = T;
    } else if (Star != llvm::StringRef::npos) {
      G = Star + 1;
      T = ++Mark;
    } else {
      return false;
    }
  }
  while (G < Glob.size() && Glob[G] == '*')
    ++G;
  return G == Glob.size();
}

bool givesTypedOperands(Arch A) {
  return A == Arch::X64 || A == Arch::X86 || A == Arch::AArch64 ||
         A == Arch::ARM;
}

llvm::Expected<InstructionPattern>
InstructionPattern::parse(llvm::StringRef Text) {
  namespace limits = limits::decode;
  InstructionPattern Out;
  llvm::SmallVector<llvm::StringRef, 8> Parts;
  Text.split(Parts, ';');
  for (llvm::StringRef Part : Parts) {
    Part = Part.trim();
    if (Part.empty())
      return failure("a step of the pattern is empty");
    Step S;
    if (llvm::StringRef Count = Part; Count.consume_front("...")) {
      // Up to so many instructions of any kind.
      Count = Count.trim();
      S.Gap = limits::kDefaultPatternGap;
      if (!Count.empty() && (Count.getAsInteger(10, S.Gap) || !S.Gap ||
                             S.Gap > limits::kMaxPatternGap))
        return failure("... takes a count of 1 to " +
                       llvm::Twine(limits::kMaxPatternGap) + ", not " + Count);
      if (Out.Steps.empty() || Out.Steps.back().Gap)
        return failure("a pattern begins with an instruction, and one gap "
                       "does not follow another");
      Out.Reach += S.Gap;
      Out.Steps.push_back(std::move(S));
      continue;
    }
    const size_t Space = Part.find_first_of(" \t");
    S.Mnemonic = Part.substr(0, Space).lower();
    const llvm::StringRef Operands =
        Space == llvm::StringRef::npos ? "" : Part.substr(Space).trim();
    if (!Operands.empty()) {
      S.AnyOperands = false;
      for (llvm::StringRef Each : splitOperands(Operands)) {
        if (Each.empty())
          return failure("an operand of " + S.Mnemonic + " is empty");
        Operand O;
        const std::string Spelled = squeeze(Each);
        llvm::StringRef Bits = Spelled, Name = Spelled, Digits = Spelled;
        const bool Negative = Digits.consume_front("-");
        const std::optional<uint64_t> Magnitude = parseUnsignedDecimalOrHex(
            std::string_view(Digits.data(), Digits.size()));
        unsigned Width = 0;
        if (Spelled == "*") {
          O.Type = Operand::Any;
        } else if (Spelled == "imm") {
          O.Type = Operand::Imm;
        } else if (Spelled == "mem") {
          O.Type = Operand::Mem;
        } else if (Spelled == "reg") {
          O.Type = Operand::Reg;
        } else if (Bits.consume_front("reg") &&
                   llvm::all_of(Bits, llvm::isDigit) &&
                   !Bits.getAsInteger(10, Width) && Width >= 8 &&
                   Width <= 512 && llvm::isPowerOf2_32(Width)) {
          O.Type = Operand::Reg;
          O.Bits = Width;
        } else if (Name.consume_front("->")) {
          if (Name.empty())
            return failure("-> takes a name");
          O.Type = Operand::Name;
          O.Glob = Name.str();
        } else if (Magnitude &&
                   (!Negative || *Magnitude <= uint64_t(1) << 63)) {
          O.Type = Operand::Number;
          O.Magnitude = *Magnitude;
          O.Negative = Negative && *Magnitude != 0;
        } else {
          O.Type = Operand::Text;
          O.Glob = Spelled;
        }
        Out.Typed |= O.Type != Operand::Any && O.Type != Operand::Text;
        S.Operands.push_back(std::move(O));
      }
    }
    ++Out.Reach;
    Out.Steps.push_back(std::move(S));
  }
  if (Out.Steps.back().Gap)
    return failure("a pattern ends with an instruction");
  if (Out.Steps.size() > limits::kMaxPatternSteps)
    return failure("a pattern has at most " +
                   llvm::Twine(limits::kMaxPatternSteps) + " steps");
  return Out;
}

bool InstructionPattern::mentions(llvm::StringRef Mnemonic) const {
  return llvm::any_of(Steps, [&](const Step &S) {
    return !S.Gap && matchesGlob(S.Mnemonic, Mnemonic);
  });
}

bool InstructionPattern::takes(
    const Step &S, const PatternInstruction &I,
    llvm::function_ref<bool(va_t, llvm::StringRef)> Named) const {
  if (!matchesGlob(S.Mnemonic, I.Mnemonic))
    return false;
  if (S.AnyOperands)
    return true;
  if (S.Operands.size() != I.Operands.size())
    return false;
  for (size_t N = 0; N < S.Operands.size(); ++N) {
    const Operand &Want = S.Operands[N];
    const PatternOperand &Has = I.Operands[N];
    bool Taken = false;
    switch (Want.Type) {
    case Operand::Any:
      Taken = true;
      break;
    case Operand::Reg:
      Taken = Has.Type == PatternOperand::Register &&
              (!Want.Bits || Has.Bits == Want.Bits);
      break;
    case Operand::Imm:
      Taken = Has.Type == PatternOperand::Immediate;
      break;
    case Operand::Mem:
      Taken = Has.Type == PatternOperand::Memory;
      break;
    case Operand::Number: {
      // The value within the operand's bits, as the immediate search
      // reads one: -1 is 0xFF in a byte and 0xFFFFFFFF in a doubleword.
      if (Has.Type != PatternOperand::Immediate || !Has.Value || !Has.Bits)
        break;
      const uint64_t Mask = maskOf(Has.Bits);
      Taken = Want.Negative
                  ? Want.Magnitude <= uint64_t(1) << (Has.Bits - 1) &&
                        *Has.Value == ((uint64_t(0) - Want.Magnitude) & Mask)
                  : Want.Magnitude <= Mask && *Has.Value == Want.Magnitude;
      break;
    }
    case Operand::Name:
      Taken = Has.Target && Named(*Has.Target, Want.Glob);
      break;
    case Operand::Text: {
      // x86 prints a memory operand's size before it ("qword ptr [rax]"):
      // a glob may leave that out.
      const size_t Sized = Has.Text.find("ptr");
      Taken = matchesGlob(Want.Glob, Has.Text) ||
              (Sized != std::string::npos &&
               llvm::all_of(llvm::StringRef(Has.Text).take_front(Sized),
                            llvm::isAlpha) &&
               matchesGlob(Want.Glob,
                           llvm::StringRef(Has.Text).drop_front(Sized + 3)));
      break;
    }
    }
    if (!Taken)
      return false;
  }
  return true;
}

bool InstructionPattern::matchFrom(
    llvm::ArrayRef<PatternInstruction> Run, size_t Start, size_t At,
    size_t StepIndex, std::vector<size_t> &Taken, std::vector<char> &Dead,
    llvm::function_ref<bool(va_t, llvm::StringRef)> Named) const {
  if (StepIndex == Steps.size())
    return true;
  // A step that failed at an instruction fails there again: each pair is
  // tried once, whatever the gaps before it took.
  char &Failed = Dead[StepIndex * (Reach + 1) + (At - Start)];
  if (Failed)
    return false;
  const Step &S = Steps[StepIndex];
  if (S.Gap) {
    // As few instructions as let the rest match.
    for (unsigned Skipped = 0; Skipped <= S.Gap; ++Skipped)
      if (matchFrom(Run, Start, At + Skipped, StepIndex + 1, Taken, Dead,
                    Named))
        return true;
  } else if (At < Run.size() && takes(S, Run[At], Named)) {
    Taken.push_back(At);
    if (matchFrom(Run, Start, At + 1, StepIndex + 1, Taken, Dead, Named))
      return true;
    Taken.pop_back();
  }
  Failed = 1;
  return false;
}

std::optional<std::vector<size_t>> InstructionPattern::matchAt(
    llvm::ArrayRef<PatternInstruction> Run, size_t Start,
    llvm::function_ref<bool(va_t, llvm::StringRef)> Named) const {
  std::vector<size_t> Taken;
  std::vector<char> Dead((Steps.size() + 1) * (Reach + 1), 0);
  if (!matchFrom(Run, Start, Start, 0, Taken, Dead, Named))
    return std::nullopt;
  return Taken;
}

PatternInstruction describeInstruction(const Decoder &D, const DecodedInsn &I,
                                       Arch A, bool WithOperands) {
  PatternInstruction Out;
  Out.Address = I.Addr;
  Out.Size = I.Size;
  if (!I.Raw)
    return Out;
  Out.Mnemonic = llvm::StringRef(I.Raw->mnemonic).lower();
  if (!WithOperands)
    return Out;
  const llvm::SmallVector<llvm::StringRef, 4> Texts =
      splitOperands(I.Raw->op_str);
  for (llvm::StringRef Text : Texts) {
    PatternOperand O;
    O.Text = squeeze(Text);
    Out.Operands.push_back(std::move(O));
  }
  if (!givesTypedOperands(A) || !I.Raw->detail)
    return Out;
  const bool Transfer = cs_insn_group(D.getHandle(), I.Raw, CS_GRP_CALL) ||
                        cs_insn_group(D.getHandle(), I.Raw, CS_GRP_JUMP);
  if (A == Arch::X64 || A == Arch::X86) {
    // The decoder's operands are the printed ones, in their order; an
    // instruction it prints otherwise keeps its operands as text.
    const cs_x86 &X = I.Raw->detail->x86;
    if (X.op_count != Out.Operands.size())
      return Out;
    const uint64_t AddressMask = A == Arch::X86 ? maskOf(32) : UINT64_MAX;
    for (unsigned N = 0; N < X.op_count; ++N) {
      const cs_x86_op &Op = X.operands[N];
      PatternOperand &O = Out.Operands[N];
      switch (Op.type) {
      case X86_OP_REG:
        O.Type = PatternOperand::Register;
        O.Bits = Op.size * 8u;
        break;
      case X86_OP_IMM:
        O.Type = PatternOperand::Immediate;
        O.Bits = Op.size * 8u;
        if (O.Bits && O.Bits <= 64)
          O.Value = uint64_t(Op.imm) & maskOf(O.Bits);
        if (Transfer)
          O.Target = uint64_t(Op.imm) & AddressMask;
        break;
      case X86_OP_MEM:
        O.Type = PatternOperand::Memory;
        if (Op.mem.index != X86_REG_INVALID)
          break;
        if (Op.mem.base == X86_REG_RIP)
          O.Target = I.Addr + I.Size + uint64_t(Op.mem.disp);
        else if (Op.mem.base == X86_REG_INVALID &&
                 Op.mem.segment == X86_REG_INVALID)
          O.Target = uint64_t(Op.mem.disp) & AddressMask;
        break;
      default:
        break;
      }
    }
    return Out;
  }
  // ARM and AArch64 print register lists and shifts with commas of their
  // own, so an operand is known by how it is spelled: "#5" an immediate, a
  // bare number a label, "[x1]" memory, a register by its name.
  std::optional<NativeOperands> Typed;
  for (unsigned N = 0; N < Out.Operands.size(); ++N) {
    PatternOperand &O = Out.Operands[N];
    const llvm::StringRef Text = O.Text;
    const llvm::StringRef Digits =
        Text.starts_with("#") ? Text.drop_front() : Text;
    const std::optional<int64_t> Spelled =
        parseSignedDecimalOrHex(std::string_view(Digits.data(), Digits.size()));
    if (Text.starts_with("#") || Spelled) {
      O.Type = PatternOperand::Immediate;
      if (!Typed)
        Typed = describeNativeOperands(D, I, A, /*IncludeRegisters=*/false);
      if (const std::optional<NativeImmediate> Immediate =
              nativeImmediateAt(*Typed, I, A, N)) {
        O.Value = Immediate->Value;
        O.Bits = Immediate->Bits;
      } else if (Spelled) {
        // A label is no immediate of the decoder's: its text is its
        // address.
        O.Value = uint64_t(*Spelled);
        O.Bits = 64;
      }
      if (Transfer && O.Value)
        O.Target = *O.Value;
    } else if (Text.contains('[')) {
      O.Type = PatternOperand::Memory;
    } else if (const std::optional<unsigned> Bits = armRegisterBits(Text, A)) {
      O.Type = PatternOperand::Register;
      O.Bits = *Bits;
    }
  }
  return Out;
}

} // namespace neverd
