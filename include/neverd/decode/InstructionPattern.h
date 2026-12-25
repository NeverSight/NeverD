//===- InstructionPattern.h - Instruction sequence patterns ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A pattern over a sequence of decoded instructions, for searching code:
///
///     mov reg64, imm; ...4; call ->malloc
///
/// Steps are parted by ';'. A step is "..." for up to that many
/// instructions of any kind (kDefaultPatternGap without a number), or a
/// mnemonic with its operands parted by ','. A mnemonic and an operand's
/// text are globs ('*' any run, '?' one character) over what the listing
/// prints, without regard to case or spaces. A step without operands takes
/// an instruction whatever its operands; with operands it takes one of
/// exactly that many. An operand is one of
///
///     *                 any operand
///     reg, reg8..reg128 a register, of that many bits
///     imm               an immediate
///     42, -1, 0x10      an immediate of that value in its operand's bits
///     mem               a memory operand
///     ->NAME            an address named NAME, a glob: a transfer's
///                       destination, or the place a memory operand of a
///                       fixed address reads, as a call through an import's
///                       slot does
///     [rbp - 0x10]      the operand's text; the size x86 prints before a
///                       memory operand ("qword ptr") may be left out
///
/// The classes and "->" read typed operands, which x86 and ARM images give;
/// mnemonics and operand text match on every architecture.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_DECODE_INSTRUCTIONPATTERN_H
#define NEVERD_DECODE_INSTRUCTIONPATTERN_H

#include "neverd/Common.h"
#include "neverd/decode/Decoder.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/Error.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace neverd {

/// One operand of a decoded instruction, as a pattern reads it.
struct PatternOperand {
  enum Kind : uint8_t { Register, Immediate, Memory, Other } Type = Other;
  /// Its text as the listing prints it, in lower case and without spaces.
  std::string Text;
  /// A register's bits, or an immediate's operand's; 0 where unknown.
  unsigned Bits = 0;
  /// An immediate's value within its bits.
  std::optional<uint64_t> Value;
  /// The address the operand names: a transfer's destination, or the place
  /// a memory operand of a fixed address reads.
  std::optional<va_t> Target;
};

/// A decoded instruction, as a pattern reads it.
struct PatternInstruction {
  va_t Address = 0;
  uint16_t Size = 0;
  /// In lower case.
  std::string Mnemonic;
  std::vector<PatternOperand> Operands;
};

class InstructionPattern {
public:
  /// Read \p Text; an error says what of it is no pattern.
  static llvm::Expected<InstructionPattern> parse(llvm::StringRef Text);

  /// Whether a step may take an instruction of \p Mnemonic (in lower case),
  /// so that its operands are worth describing.
  bool mentions(llvm::StringRef Mnemonic) const;
  /// Whether a step reads an operand's class, value or name: what typed
  /// operands alone give.
  bool readsTypedOperands() const { return Typed; }
  /// The most instructions a match spans.
  size_t reach() const { return Reach; }

  /// The instructions of \p Run that the steps take, in order, where the
  /// pattern matches from \p Run[\p Start]; \p Named says whether an address
  /// carries a name a glob matches.
  std::optional<std::vector<size_t>>
  matchAt(llvm::ArrayRef<PatternInstruction> Run, size_t Start,
          llvm::function_ref<bool(va_t, llvm::StringRef)> Named) const;

private:
  struct Operand {
    enum Kind : uint8_t { Any, Reg, Imm, Mem, Number, Name, Text } Type = Any;
    /// The bits a register class asks for; 0 for any.
    unsigned Bits = 0;
    /// A number's magnitude, and whether it is negative.
    uint64_t Magnitude = 0;
    bool Negative = false;
    /// A name's or a text's glob.
    std::string Glob;
  };
  struct Step {
    /// 0 for an instruction; else the most instructions a gap takes.
    unsigned Gap = 0;
    std::string Mnemonic;
    bool AnyOperands = true;
    std::vector<Operand> Operands;
  };

  bool takes(const Step &S, const PatternInstruction &I,
             llvm::function_ref<bool(va_t, llvm::StringRef)> Named) const;
  bool matchFrom(llvm::ArrayRef<PatternInstruction> Run, size_t Start,
                 size_t At, size_t StepIndex, std::vector<size_t> &Taken,
                 std::vector<char> &Dead,
                 llvm::function_ref<bool(va_t, llvm::StringRef)> Named) const;

  std::vector<Step> Steps;
  bool Typed = false;
  size_t Reach = 0;
};

/// Whether \p Text, in lower case and without spaces, matches \p Glob.
bool matchesGlob(llvm::StringRef Glob, llvm::StringRef Text);

/// Whether instructions of \p A give typed operands.
bool givesTypedOperands(Arch A);

/// \p I as a pattern reads it. Its operands are described with
/// \p WithOperands: typed on x86 and ARM, by their text alone elsewhere.
PatternInstruction describeInstruction(const Decoder &D, const DecodedInsn &I,
                                       Arch A, bool WithOperands);

} // namespace neverd

#endif // NEVERD_DECODE_INSTRUCTIONPATTERN_H
