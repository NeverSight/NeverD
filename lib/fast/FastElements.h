//===- FastElements.h - One operation on every element ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A lifter writes what a vector instruction does out in full: for each
/// element a part of every operand, the operation on those, and then the
/// elements put together again. An instruction on 64 bytes comes to several
/// hundred operations so, all of them alike. The walk keeps such a run as the
/// one operation it is, which it finds in the lifter's own operations: every
/// element has to come of the same operation on the same operands, each at its
/// own place in them, so the lifter alone says what an instruction does.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_FAST_FASTELEMENTS_H
#define NEVERD_LIB_FAST_FASTELEMENTS_H

#include "FastOperation.h"

#include "neverd/ir/NdOps.h"

#include "llvm/ADT/ArrayRef.h"

#include <array>
#include <cstdint>
#include <vector>

namespace neverd::fast {

/// An operation done to each element of vectors. The operands are named A, B
/// and C in the order it takes them.
struct ElementOperation {
  enum Kind : uint8_t {
    /// Opcode on the elements of A and B, or on those of A and the number B.
    Each,
    /// All ones where the elements of A and B are equal, zero elsewhere.
    Equal,
    /// All ones where that of A is the greater, signed, zero elsewhere.
    Greater,
    /// That of A where it is less than that of B by Opcode, else that of B.
    Least,
    /// That of B where that of A is less than it by Opcode, else that of A.
    Greatest,
    /// The number B, which has the highest bit alone, where the mask A has the
    /// element's bit, zero elsewhere.
    Signs,
    /// All ones where the mask A has the element's bit, zero elsewhere.
    Ones,
    /// That of B where the mask A has the element's bit, zero elsewhere.
    Kept,
    /// That of C where the mask B has the element's bit, that of A elsewhere.
    Merged,
    /// Those of the low halves of A and B by turns, in every 16 bytes.
    Low,
    /// Those of their high halves.
    High,
    /// In every 16 bytes the four of A's that the bits of the number B name,
    /// two bits for each.
    Shuffled,
    /// The product of the low halves of A's and B's, each widened to the
    /// element's bytes by Opcode.
    Halves,
    /// No vector but a mask, a bit for each of A's elements: its highest.
    Gathered,
    /// The same where the bit says whether Opcode holds of the elements of A
    /// and B.
    Compared,
    /// The same where it says whether the two have a bit in common, or none
    /// where Opcode is the equality.
    Tested,
    /// A in the place of every element, as wide as it is: a number, or a
    /// vector of 16 or 32 bytes.
    Repeated,
  } Does;
  /// What Each does, the comparison of Least, Greatest and Compared, or how
  /// Halves widens.
  NdOp Opcode;

  /// Whether it makes a mask of vectors, and no vector.
  constexpr bool makesMask() const {
    return Does == Gathered || Does == Compared || Does == Tested;
  }
  /// Whether it puts elements of its operands in other places and computes
  /// nothing.
  constexpr bool movesElements() const {
    return Does == Low || Does == High || Does == Shuffled;
  }
  /// Whether it makes each element of the ones in its place alone, and of
  /// numbers.
  constexpr bool worksInPlace() const {
    return Does == Each || Does == Equal || Does == Greater || Does == Least ||
           Does == Greatest || Does == Halves;
  }
};

/// The operations there are, one row for each. A walked operation and a value
/// name one with the bytes of its elements in a single number: elementCode().
inline constexpr ElementOperation kElementOperations[] = {
    {ElementOperation::Each, NdOp::INT_ADD},
    {ElementOperation::Each, NdOp::INT_SUB},
    {ElementOperation::Each, NdOp::INT_MULT},
    {ElementOperation::Each, NdOp::INT_LEFT},
    {ElementOperation::Each, NdOp::INT_RIGHT},
    {ElementOperation::Each, NdOp::INT_ASHR},
    {ElementOperation::Equal, NdOp::INT_EQUAL},
    {ElementOperation::Greater, NdOp::INT_SLESS},
    {ElementOperation::Least, NdOp::INT_LESS},
    {ElementOperation::Least, NdOp::INT_SLESS},
    {ElementOperation::Greatest, NdOp::INT_LESS},
    {ElementOperation::Greatest, NdOp::INT_SLESS},
    {ElementOperation::Signs, NdOp::SELECT},
    {ElementOperation::Ones, NdOp::SELECT},
    {ElementOperation::Kept, NdOp::SELECT},
    {ElementOperation::Merged, NdOp::SELECT},
    {ElementOperation::Low, NdOp::CONCAT},
    {ElementOperation::High, NdOp::CONCAT},
    {ElementOperation::Shuffled, NdOp::CONCAT},
    {ElementOperation::Halves, NdOp::INT_ZEXT},
    {ElementOperation::Halves, NdOp::INT_SEXT},
    {ElementOperation::Gathered, NdOp::INT_OR},
    {ElementOperation::Compared, NdOp::INT_EQUAL},
    {ElementOperation::Compared, NdOp::INT_NOTEQUAL},
    {ElementOperation::Compared, NdOp::INT_LESS},
    {ElementOperation::Compared, NdOp::INT_LESSEQUAL},
    {ElementOperation::Compared, NdOp::INT_SLESS},
    {ElementOperation::Compared, NdOp::INT_SLESSEQUAL},
    {ElementOperation::Tested, NdOp::INT_NOTEQUAL},
    {ElementOperation::Tested, NdOp::INT_EQUAL},
    {ElementOperation::Repeated, NdOp::COPY},
};

/// The number of an operation of kElementOperations on elements of 1, 2, 4 or
/// 8 bytes. None is zero, and all are below 128.
constexpr uint8_t elementCode(ElementOperation::Kind Does, NdOp Opcode,
                              unsigned Bytes) {
  for (size_t Row = 0; Row != std::size(kElementOperations); ++Row)
    if (kElementOperations[Row].Does == Does &&
        kElementOperations[Row].Opcode == Opcode)
      for (unsigned Log = 0; Log != 4; ++Log)
        if (Bytes == 1u << Log)
          return static_cast<uint8_t>(Row * 4 + Log + 1);
  return 0;
}
static_assert(std::size(kElementOperations) * 4 < 128);
/// The one of Repeated, whose operand alone says how wide an element is.
inline constexpr uint8_t kRepeatedElement =
    elementCode(ElementOperation::Repeated, NdOp::COPY, 1);

inline constexpr const ElementOperation &elementOperation(uint8_t Code) {
  return kElementOperations[(Code - 1) / 4];
}
inline constexpr unsigned elementBytes(uint8_t Code) {
  return 1u << ((Code - 1) % 4);
}
/// What a run of \p Code does to each element last.
inline constexpr NdOp elementOpcode(uint8_t Code) {
  const ElementOperation &Op = elementOperation(Code);
  return Op.Does == ElementOperation::Halves ? NdOp::INT_MULT : Op.Opcode;
}

/// Where element \p K of what Low, High or Shuffled makes comes from, for
/// elements of \p Bytes each: whether from the second operand, and which one
/// of its elements it is. \p Order is the number Shuffled takes.
struct MovedElement {
  bool Second;
  unsigned Element;
};
inline constexpr MovedElement movedElement(ElementOperation::Kind Does,
                                           unsigned Bytes, unsigned K,
                                           uint64_t Order = 0) {
  const unsigned Lane = 16 / Bytes, First = K / Lane * Lane, At = K % Lane;
  if (Does == ElementOperation::Shuffled)
    return {false, First + unsigned(Order >> (2 * At) & 3)};
  return {At % 2 != 0,
          First + At / 2 + (Does == ElementOperation::High ? Lane / 2 : 0)};
}

/// Finds the runs in the operations of one instruction. Keeps its memory from
/// one to the next.
class ElementRuns {
public:
  /// An operation to keep: the one at place At, or in its place the whole run
  /// it ends, whose operands are Inputs.
  struct Kept {
    uint32_t At = 0;
    uint8_t Elements = 0;
    uint8_t NumInputs = 0;
    std::array<WalkVar, 3> Inputs;
  };
  /// What to keep of \p Lifted, the operations of one instruction, in their
  /// order; nothing where there is no run in them.
  llvm::ArrayRef<Kept> find(llvm::ArrayRef<LowOp> Lifted);

private:
  /// What the output of an operation is known to be.
  struct Known {
    enum : uint8_t {
      Nothing,
      /// The number Bits.
      Number,
      /// Bytes bytes of A from byte First on.
      Part,
      /// Half as many of A from byte First on, widened to Bytes by Opcode.
      Widened,
      /// The mask A moved down by First bits, and its bit First alone.
      Moved,
      Bit,
      /// The bits that the Bytes bytes of A and B from byte First share.
      Shared,
      /// As a number, whether Opcode holds of the Bytes bytes of A and B from
      /// byte First, or of what those share and zero.
      Test,
      SharedTest,
      /// The highest bit of A's element First, of Bytes bytes, as a number.
      Top,
      /// The elements First to First + Count of the operation Code on A, B
      /// and C, of Bytes bytes each. B is the number Bits where it is null.
      Run,
      /// Count elements taken over as they are, from Taken[First] on.
      Moves,
    } Is = Nothing;
    uint8_t Code = 0;
    NdOp Opcode = NdOp::NOP;
    uint8_t Bytes = 0;
    uint16_t First = 0;
    uint16_t Count = 0;
    /// How many registers the instruction had written, and temporaries anew.
    uint32_t Written = 0;
    const NdVar *A = nullptr;
    const NdVar *B = nullptr;
    const NdVar *C = nullptr;
    uint64_t Bits = 0;
  };
  /// An element of a vector taken over as it is.
  struct Moved {
    const NdVar *From;
    uint32_t Element;
  };
  const Known &of(const NdVar &V, Known &Constant) const;
  Known afterChoice(const LowOp &Op, uint32_t Written) const;
  static bool isTop(const Known &K);
  static bool isFlag(const Known &K);
  static Known gathered(const Known &K, unsigned At);
  Known sideBySide(const Known &High, const Known &Low);
  void nameMoves(Known &K, unsigned Size) const;
  static bool whole(const Known &K, const LowOp &Op);

  std::vector<Known> Found;
  /// By slot of the lifter's temporaries, the operation that gave it its
  /// value last, counted from one; and by operation, the one that had given
  /// its output's slot one before.
  std::vector<uint32_t> GivenBy;
  std::vector<uint32_t> Earlier;
  std::vector<Moved> Taken;
  size_t SlotsUsed = 0;
  std::vector<uint8_t> Needed;
  std::vector<Kept> Keeps;
};

} // namespace neverd::fast

#endif // NEVERD_LIB_FAST_FASTELEMENTS_H
