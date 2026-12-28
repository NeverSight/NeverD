//===- DWARFFrames.cpp - Frames as DWARF describes them -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "DWARFFrames.h"

#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/DebugInfo/DWARF/DWARFDebugFrame.h"
#include "llvm/DebugInfo/DWARF/LowLevel/DWARFUnwindTable.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MathExtras.h"

#include <optional>
#include <utility>

namespace neverd::dwarf_loader_detail {
namespace {

using namespace llvm::dwarf;
using Kind = FrameLocation::Kind;
using Base = FrameLocation::Base;

/// Runs the operations that compute an address.
class AddressReader {
public:
  /// What the operations put on top, or none where one of them is unknown.
  std::optional<FrameLocation> read(const llvm::DWARFExpression &Expression) {
    for (auto Op = Expression.begin(); Op != Expression.end(); ++Op) {
      if (Op->isError())
        return std::nullopt;
      // An operand the expression ends before reads as a zero of no bytes.
      uint64_t Begin = Op.getOffset() + 1;
      for (uint64_t End : Op->getOperandEndOffsets()) {
        if (End <= Begin)
          return std::nullopt;
        Begin = End;
      }
      if (!apply(Op->getCode(), Op->getRawOperands()))
        return std::nullopt;
    }
    if (Stack.empty())
      return std::nullopt;
    return Stack.back().Location;
  }

private:
  struct Value {
    FrameLocation Location;
    /// It is the number Offset, and no address of anything known.
    bool IsNumber = false;
  };

  bool push(FrameLocation Location) {
    Stack.push_back({Location});
    return true;
  }

  bool place(Base From, int64_t Offset, uint64_t Register = 0) {
    return push({Kind::Placed, From, Offset, Register});
  }

  bool pushNumber(uint64_t Number) {
    push({Kind::Outside, Base::FrameBase, static_cast<int64_t>(Number)});
    Stack.back().IsNumber = true;
    return true;
  }

  /// Adds what is on top to what is below it, or takes it away.
  bool combine(bool Subtract) {
    if (Stack.size() < 2)
      return false;
    Value Right = Stack.pop_back_val();
    Value &Left = Stack.back();
    if (!Subtract && Left.IsNumber)
      std::swap(Left, Right);
    int64_t &Offset = Left.Location.Offset;
    if (Right.IsNumber)
      return Subtract
                 ? !llvm::SubOverflow(Offset, Right.Location.Offset, Offset)
                 : !llvm::AddOverflow(Offset, Right.Location.Offset, Offset);
    // An address of the frame and what no one knows are an unknown address.
    Left.IsNumber = false;
    return Left.Location.Where != Kind::Placed &&
           Right.Location.Where != Kind::Placed;
  }

  bool apply(uint8_t Code, llvm::ArrayRef<uint64_t> Operands) {
    const auto Signed = [&](size_t I) {
      return static_cast<int64_t>(Operands[I]);
    };
    if (Code >= DW_OP_lit0 && Code <= DW_OP_lit31)
      return pushNumber(Code - DW_OP_lit0);
    if (Code >= DW_OP_breg0 && Code <= DW_OP_breg31)
      return place(Base::Register, Signed(0), Code - DW_OP_breg0);
    switch (Code) {
    case DW_OP_nop:
      return true;
    case DW_OP_fbreg:
      return place(Base::FrameBase, Signed(0));
    case DW_OP_call_frame_cfa:
      return place(Base::FrameAddress, 0);
    case DW_OP_bregx:
      return place(Base::Register, Signed(1), Operands[0]);
    case DW_OP_const1u:
    case DW_OP_const1s:
    case DW_OP_const2u:
    case DW_OP_const2s:
    case DW_OP_const4u:
    case DW_OP_const4s:
    case DW_OP_const8u:
    case DW_OP_const8s:
    case DW_OP_constu:
    case DW_OP_consts:
      return pushNumber(Operands[0]);
    case DW_OP_plus_uconst:
      return pushNumber(Operands[0]) && combine(/*Subtract=*/false);
    case DW_OP_plus:
      return combine(/*Subtract=*/false);
    case DW_OP_minus:
      return combine(/*Subtract=*/true);
    case DW_OP_addr:
    case DW_OP_addrx:
    case DW_OP_constx:
    case DW_OP_GNU_addr_index:
    case DW_OP_GNU_const_index:
      return push({Kind::Outside});
    case DW_OP_deref:
    case DW_OP_deref_size:
    case DW_OP_form_tls_address:
    case DW_OP_GNU_push_tls_address:
      // What they find is no address in the frame, wherever they look.
      if (Stack.empty())
        return false;
      Stack.back() = {{Kind::Outside}};
      return true;
    case DW_OP_entry_value:
    case DW_OP_GNU_entry_value:
      return push({Kind::Outside});
    default:
      return false;
    }
  }

  llvm::SmallVector<Value, 4> Stack;
};

/// Whether an operation makes the expression describe something else than the
/// address of one object in memory.
bool describesNoMemory(uint8_t Code) {
  if (Code >= DW_OP_reg0 && Code <= DW_OP_reg31)
    return true;
  switch (Code) {
  case DW_OP_regx:
  case DW_OP_stack_value:
  case DW_OP_implicit_value:
  case DW_OP_implicit_pointer:
  case DW_OP_GNU_implicit_pointer:
  case DW_OP_piece:
  case DW_OP_bit_piece:
    return true;
  default:
    return false;
  }
}

} // namespace

FrameLocation readFrameLocation(const llvm::DWARFExpression &Expression,
                                bool IsFrameBase) {
  const auto Begin = Expression.begin();
  if (Begin == Expression.end())
    return {Kind::Outside};
  if (IsFrameBase && !Begin->isError()) {
    const uint8_t Code = Begin->getCode();
    if (Code >= DW_OP_reg0 && Code <= DW_OP_reg31)
      return {Kind::Placed, Base::Register, 0, uint64_t(Code - DW_OP_reg0)};
    if (Code == DW_OP_regx)
      return {Kind::Placed, Base::Register, 0, Begin->getRawOperand(0)};
  }
  for (const auto &Op : Expression) {
    if (Op.isError())
      break;
    if (describesNoMemory(Op.getCode()))
      return {Kind::Outside};
  }
  return AddressReader().read(Expression).value_or(FrameLocation());
}

llvm::SmallVector<FrameAddressRule, 8>
frameAddressRules(const llvm::dwarf::FDE &FDE) {
  auto Rows = llvm::dwarf::createUnwindTable(&FDE);
  if (!Rows) {
    llvm::consumeError(Rows.takeError());
    return {};
  }
  llvm::SmallVector<FrameAddressRule, 8> Rules;
  for (const llvm::dwarf::UnwindRow &Row : *Rows) {
    FrameAddressRule Rule;
    const llvm::dwarf::UnwindLocation &Address = Row.getCFAValue();
    if (Address.getLocation() == llvm::dwarf::UnwindLocation::RegPlusOffset) {
      Rule.Register = Address.getRegister();
      Rule.Bytes = Address.getOffset();
    }
    if (Row.hasAddress())
      Rule.From = Row.getAddress() - FDE.getInitialLocation();
    Rules.push_back(Rule);
  }
  return Rules;
}

} // namespace neverd::dwarf_loader_detail
