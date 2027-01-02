//===- FastPrint.cpp - Text of the fast route -----------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The fast route's pseudocode writer.
///
//===----------------------------------------------------------------------===//

#include "FastPrint.h"

#include "FastFixedAddresses.h"
#include "FastImageBytes.h"
#include "FastPrototype.h"
#include "SPU/FastSPUArguments.h"

#include "neverd/Limits.h"
#include "neverd/backend/c/render/AArch64/AArch64BreakC.h"
#include "neverd/fast/Limits.h"
#include "neverd/ir/FloatConversion.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/intrinsics/IntrinsicInstructionText.h"
#include "neverd/ir/intrinsics/Intrinsics.h"
#include "neverd/ir/intrinsics/SPU/Effects.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/lift/SPU/SPURegisters.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/HybridTransfer.h"
#include "neverd/support/ProloguePatterns.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/bit.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <utility>

using namespace neverd;
using namespace neverd::fast;

namespace {

// Recover the operands of a normalized frame-byte store. The value graph
// can place the frame base on either side of the addition.
std::pair<Value, Value> frameByteIndex(const ValueGraph &Values,
                                       const Statement &S) {
  if (!S.IndexedFrameBytes || !Values.isOperation(S.A, NdOp::INT_ADD))
    return {};
  const ValueNode &N = Values.node(S.A);
  if (Values.isStack(N.A))
    return {N.A, N.B};
  if (Values.isStack(N.B))
    return {N.B, N.A};
  return {};
}

/// The floating formats the text writes as C types: float, double, and the
/// x87's extended format as the long double it is where that format is
/// read.
bool isFloatFormat(unsigned Bytes) {
  return Bytes == 4 || Bytes == 8 || Bytes == 10;
}

const char *floatTypeName(unsigned Bytes) {
  return Bytes == 4 ? "float" : Bytes == 8 ? "double" : "long double";
}

/// The suffix of the C library's name of a function on a format: none for
/// double, f for float, l for long double.
const char *floatSuffix(unsigned Bytes) {
  return Bytes == 4 ? "f" : Bytes == 8 ? "" : "l";
}

} // namespace

namespace {

/// Calls \p Visit with the index of every byte of \p Flags that is set, lowest
/// first. Few are, of the many cells a machine has, and every function asks:
/// thirty-two are passed over at once.
template <typename Fn>
void forEachSet(llvm::ArrayRef<uint8_t> Flags, Fn Visit) {
  using Words = std::array<uint64_t, 4>;
  const size_t Count = Flags.size();
  size_t First = 0;
  const auto Each = [&](size_t End) {
    for (; First != End; ++First)
      if (Flags[First])
        Visit(static_cast<uint32_t>(First));
  };
  while (Count - First >= sizeof(Words)) {
    Words Together;
    std::memcpy(&Together, Flags.data() + First, sizeof(Words));
    if (Together[0] | Together[1] | Together[2] | Together[3])
      Each(First + sizeof(Words));
    else
      First += sizeof(Words);
  }
  Each(Count);
}

/// Needs bits. Settled is set where a block has counted how deep the value
/// nests and whether it needs a name, and NamesInside with it where the value
/// needs one or is made of one that does.
enum : uint8_t {
  NeedsName = 1,
  StaleRead = 2,
  InStatements = 4,
  Settled = 8,
  NamesInside = 16,
  CheckedLoads = 32
};
/// What Reads says of a value: that it contains a read of memory; that it
/// is an address of the frame; and of such an address, once a read of the
/// slot there asked, whether the slot is one variable of one width in the
/// text.
enum : uint8_t {
  ReadsMemory = 1,
  IsFrameAddress = 2,
  SlotAsked = 4,
  PlainSlot = 8
};

/// What a value is to the stack protector's frame slot: nothing; a read of
/// it or its address; or the difference between the guard kept there and
/// the guard itself.
enum : uint8_t { NoTouch = 0, TouchesSlot = 1, IntactZero = 2 };

/// Bytes of the type C computes a value of \p Size bytes in: it widens
/// what is narrower than int to int.
unsigned naturalBytes(unsigned Size) {
  return Size <= 4 ? 4 : Size <= 8 ? 8 : Size <= 16 ? 16 : Size;
}

/// Whether a value of \p Size bytes fits a C integer type of no exact
/// width: 3, 5, 6 or 7 bytes.
bool oddBytes(unsigned Size) {
  return Size < 8 && Size != 1 && Size != 2 && Size != 4;
}

/// Bytes of the type that holds a value of \p Size bytes in a variable:
/// its own, or for a width C has no type of, the type it is computed in.
unsigned naturalHeld(unsigned Size) {
  return oddBytes(Size) ? naturalBytes(Size) : Size;
}

/// The name the text calls an instruction by that C has no operation for,
/// \p Name in the lifter's words: a compiler's own function, which starts
/// with an underscore, as it is, and anything else, as `lock or`, an
/// identifier set apart from the program's own functions.
std::string spelledIntrinsic(llvm::StringRef Name) {
  std::string Spelling = Name.empty() ? "intrinsic" : Name.lower();
  for (char &C : Spelling)
    if (!llvm::isAlnum(C) && C != '_')
      C = '_';
  if (Spelling.front() != '_')
    Spelling.insert(0, "__");
  return Spelling;
}

/// Whether \p Name is the name a listing gives a function at \p Entry that
/// no table names: `sub_` and its address.
bool automaticName(llvm::StringRef Name, va_t Entry) {
  return Name.consume_front("sub_") &&
         Name.equals_insensitive(llvm::utohexstr(Entry));
}

} // namespace

/// The parts of a vector register are named after the register of this many
/// bytes, which every machine with vectors has.
static constexpr uint16_t PartsNamedAfter = 16;

FunctionPrinter::FunctionPrinter(const BinaryImage &Image,
                                 const RegisterModel &Registers,
                                 const ValueGraph &Values,
                                 const ImageNames &Names,
                                 const llvm::DenseSet<va_t> &NeverReturns)
    : ParameterReader(Image, Registers, Values), Image(Image),
      Registers(Registers), Values(Values), Names(Names),
      NeverReturns(NeverReturns) {}

std::string FunctionPrinter::spellRegister(uint32_t Cell) const {
  for (const auto &[Named, Name] : Registers.CellNames)
    if (Named == Cell)
      return Name;
  const TargetRegInfo &Target = *Registers.Target;
  const uint64_t Offset = Registers.cellOffset(Cell);
  const unsigned Width = Registers.cellBytes(Cell);
  const auto NameOf = [&](uint64_t At, unsigned Bytes) {
    return Target.GetRegName
               ? Target.GetRegName(At, static_cast<uint16_t>(Bytes))
               : nullptr;
  };
  // The cells of a wider register after its first have no name of their
  // own: name them after the register and their place in it. A scalar bank
  // names even its single eight-byte part. A vector held in one wider cell
  // has its full architectural name.
  const uint64_t Stride = Target.VecRegStride;
  if (!Registers.holdsVector(Cell) && Offset >= Target.VecRegBase &&
      Offset - Target.VecRegBase < Target.VecRegCount * Stride &&
      (Stride <= VectorFile::PartBytes || Width < Stride)) {
    const uint64_t Within = (Offset - Target.VecRegBase) % Stride;
    if (Within % VectorFile::PartBytes == 0)
      if (const char *Name = NameOf(Offset - Within, PartsNamedAfter))
        return llvm::StringRef(Name).lower() + "_" +
               std::to_string(Within / VectorFile::PartBytes);
  }
  if (const char *Name = NameOf(Offset, Width); Name && *Name && Name[0] != '?')
    return llvm::StringRef(Name).lower();
  return "reg_" + llvm::utohexstr(Offset, /*LowerCase=*/true);
}

const std::string &FunctionPrinter::registerName(uint32_t Cell) {
  uint32_t &At = CellNameAt[Cell];
  if (!At) {
    CellNames.emplace_back();
    At = static_cast<uint32_t>(CellNames.size());
  }
  std::string &Name = CellNames[At - 1];
  if (Name.empty())
    Name = spellRegister(Cell);
  return Name;
}

void FunctionPrinter::nameVectors() {
  CellNameAt.resize(Registers.CellCount);
  const VectorFile &File = Registers.Vectors;
  for (VectorView Changes = Registers.heldVectors() ^ NamedVectors; Changes;) {
    const unsigned R = llvm::countr_zero(Changes) / 2;
    Changes &= ~(VectorView(3) << (2 * R));
    const uint64_t Offset = File.Begin + uint64_t(R) * File.Stride;
    uint32_t Cell = 0;
    unsigned Within = 0;
    if (Registers.locate(Offset, Cell, Within) && CellNameAt[Cell])
      CellNames[CellNameAt[Cell] - 1].clear();
  }
  NamedVectors = Registers.heldVectors();
}

std::string FunctionPrinter::firstPartName(uint32_t Cell) const {
  return llvm::StringRef(Registers.Target->GetRegName(
                             Registers.cellOffset(Cell), PartsNamedAfter))
             .lower() +
         "_0";
}

void FunctionPrinter::indent() { Out->append(4 * Level, ' '); }

void FunctionPrinter::hex(uint64_t Bits) {
  static const char Digits[] = "0123456789abcdef";
  char Buffer[16];
  unsigned Length = 0;
  do {
    Buffer[Length++] = Digits[Bits & 15];
    Bits >>= 4;
  } while (Bits);
  while (Length)
    Out->push_back(Buffer[--Length]);
}

void FunctionPrinter::decimal(uint64_t Bits) {
  char Buffer[20];
  unsigned Length = 0;
  do {
    Buffer[Length++] = static_cast<char>('0' + Bits % 10);
    Bits /= 10;
  } while (Bits);
  while (Length)
    Out->push_back(Buffer[--Length]);
}

void FunctionPrinter::typeName(std::string &To, unsigned Size, bool Signed) {
  if (!Signed)
    To.push_back('u');
  switch (Size) {
  case 1:
    To.append("int8_t");
    break;
  case 2:
    To.append("int16_t");
    break;
  case 4:
    To.append("int32_t");
    break;
  case 8:
    To.append("int64_t");
    break;
  default:
    To.append("int");
    To.append(std::to_string(Size * 8));
    To.append("_t");
    break;
  }
}

void FunctionPrinter::type(unsigned Size, bool Signed) {
  typeName(*Out, Size, Signed);
}

void FunctionPrinter::cellName(uint32_t Cell) {
  // A parameter the function keeps in a frame slot is named as the slot.
  for (const auto &[Kept, Offset] : Homes)
    if (Kept == Cell) {
      slot(Offset);
      return;
    }
  Out->append(registerName(Cell));
  if (!Dry && Cell < CellNamed.size())
    CellNamed[Cell] = 1;
}

void FunctionPrinter::temp(uint32_t Number) {
  if (Number >= HeldBase) {
    const HeldValue &Slot = Held[Number - HeldBase];
    memory(Slot.Address, Slot.Size, /*Space=*/0);
    return;
  }
  Out->append(Registers.TemporaryPrefix);
  decimal(Number);
}

void FunctionPrinter::releaseHeld() {
  for (const HeldValue &Slot : Held)
    if (Slot.V != NoValue && TempOf[Slot.V] >= HeldBase)
      TempOf[Slot.V] = 0;
  Held.clear();
}

bool FunctionPrinter::storesWhole(const Statement &S, uint32_t Index) {
  // Asked where the block's text is counted and where it is written: found
  // once.
  uint8_t &Known = FrameStores[Index];
  if (Known == FrameStore)
    Known = wholeStore(S, Index) ? WholeStore : OtherStore;
  return Known == WholeStore;
}

bool FunctionPrinter::wholeStore(const Statement &S, uint32_t Index) const {
  // A whole value of the kind a variable is read for. A register, or its
  // low bytes, has a name of its own, which reads better than a copy's:
  // but a parameter the function keeps in a slot is itself a slot, and
  // code that copies one to another slot goes on with the copy.
  const ValueNode &N = Values.node(S.B);
  if (N.Size != S.Size || S.Size > sizeof(uint64_t))
    return false;
  const ValueNode *Register = &N;
  if (N.Kind == ValueKind::Operation && N.Opcode == NdOp::SUBBYTES &&
      Values.asConstant(N.B) == std::optional<uint64_t>(0))
    Register = &Values.node(N.A);
  if (Register->Kind == ValueKind::Entry) {
    if (!llvm::is_contained(llvm::make_first_range(Homes), Register->A))
      return false;
  } else if (N.Kind != ValueKind::Result && N.Kind != ValueKind::Load &&
             N.Kind != ValueKind::Operation) {
    // A number, or an address of the frame.
    return false;
  }
  // No floating value, and written, in a slot the text writes as one
  // variable of that width.
  if ((S.B < FloatOf.size() && FloatOf[S.B]) || Saves[Index] ||
      Flow->storesUnread(Index))
    return false;
  const auto Use = SlotBytes.find(Values.stackOffset(S.A));
  return Use != SlotBytes.end() && Use->second.Bytes == S.Size &&
         !Use->second.Inside && !Use->second.Array && !Use->second.Overlaps &&
         !(Use->second.Points != Pointee::None && Use->second.Home);
}

bool FunctionPrinter::takesFrameAddress() {
  if (FrameAsked != FrameUnasked)
    return FrameAsked == FrameTaken;
  // An address of the frame that is computed with, stored, passed, returned
  // or kept in a register from block to block is a value of its own: what
  // is stored or called from there on may reach the frame through it.
  // print() saw the first two where it read the function's values.
  bool Is = FrameComputed & IsFrameAddress;
  for (const Statement &S : Body->Statements) {
    if (Is)
      break;
    if (S.Kind != StatementKind::Store)
      Flow->forEachUse(
          *Body, S, [&](Value V) { Is |= Values.isStackRelative(V); },
          /*Written=*/true);
  }
  if (!Is)
    for (uint32_t Id : Graph->Order)
      for (const CellValue &Out : Body->outs(Body->Blocks[Id]))
        Is |= Out.Cell != Registers.StackPointer &&
              Values.isStackRelative(Out.V) && Flow->liveOut(Id, Out.Cell);
  FrameAsked = Is ? FrameTaken : FrameKept;
  return Is;
}

void FunctionPrinter::heldAfter(const Statement &S, uint32_t Index) {
  // Anything but a store to a slot of the frame may change what a slot
  // holds, through an address of the frame the function made a value of.
  if (FrameStores[Index] == NoFrameStore) {
    if (takesFrameAddress())
      releaseHeld();
    return;
  }
  if (!Held.empty()) {
    const int64_t Offset = Values.stackOffset(S.A);
    for (HeldValue &Slot : Held)
      if (Slot.V != NoValue &&
          frameSlotsOverlap(Offset, S.Size, Slot.Offset, Slot.Size)) {
        if (TempOf[Slot.V] >= HeldBase)
          TempOf[Slot.V] = 0;
        Slot.V = NoValue;
      }
  }
  // The store's kind is asked first: the text has no name to look up for
  // a number.
  if (!storesWhole(S, Index) || TempOf[S.B] != 0 ||
      Held.size() == limits::kMaxHeldSlots)
    return;
  TempOf[S.B] = HeldBase + static_cast<uint32_t>(Held.size());
  Held.push_back({S.B, S.A, Values.stackOffset(S.A), S.Size});
  HeldStores.push_back(Index);
}

bool FunctionPrinter::padValue(const ValueNode &N) const {
  return N.B < Graph->Blocks.size() && Graph->Blocks[N.B].LandingPad &&
         Graph->Blocks[N.B].PredCount == 0 &&
         Registers.sharedAtLandingPads(N.A);
}

void FunctionPrinter::entryName(const ValueNode &N) {
  // A landing pad no path of the function reaches starts with the exception
  // object and its selector, named as the main pipeline names them, and
  // each cell a call keeps as the unwinder puts it back: what it held at
  // the call that threw, which the evaluation knows where every such call
  // held one constant or address of the frame.
  if (N.B < Graph->Blocks.size()) {
    const Block &G = Graph->Blocks[N.B];
    if (G.LandingPad && G.PredCount == 0) {
      if (N.A == Registers.ExceptionObject) {
        Out->append("eh_exception");
        return;
      }
      if (N.A == Registers.ExceptionSelector) {
        Out->append("eh_selector");
        return;
      }
      // The frame pointer the unwinder puts back is the function's frame
      // pointer, as it is everywhere else in it, and keeps its name.
      if (N.A < Registers.CallPreserved.size() &&
          Registers.CallPreserved[N.A] && N.A != Registers.FramePointer) {
        Out->append("__restored_by_unwind(");
        cellName(N.A);
        Out->push_back(')');
        return;
      }
    }
    if (Flow->lostOnEntry(N.B, N.A)) {
      Out->append("__left_by_call(");
      cellName(N.A);
      Out->push_back(')');
      return;
    }
  }
  cellName(N.A);
}

void FunctionPrinter::label(uint32_t Block) {
  Out->append("L_");
  hex(Function->Instructions[Graph->Blocks[Block].First].Address);
}

bool FunctionPrinter::isPlainSlot(Value V) const {
  // A slot of the frame the text writes as one variable is that variable
  // wherever it is read: its name, as often as the value is used.
  const ValueNode &N = Values.node(V);
  if (N.Aux != 0 || N.A >= Reads.size() || !(Reads[N.A] & IsFrameAddress) ||
      (V < FloatOf.size() && FloatOf[V]))
    return false;
  // Found for the address once: every read and write of such a slot has
  // its width.
  uint8_t &Slot = Reads[N.A];
  if (!(Slot & SlotAsked)) {
    Slot |= SlotAsked;
    if (Values.isStack(N.A))
      if (const auto Use = SlotBytes.find(Values.stackOffset(N.A));
          Use != SlotBytes.end() && Use->second.Bytes != 0 &&
          !Use->second.Inside && !Use->second.Array)
        Slot |= PlainSlot;
  }
  return (Slot & PlainSlot) != 0;
}

bool FunctionPrinter::isCheapOperation(Value V, bool Slots) const {
  const ValueNode &N = Values.node(V);
  switch (N.Opcode) {
  case NdOp::INT_ZEXT:
  case NdOp::INT_SEXT:
  case NdOp::SUBBYTES:
    return isCheap(N.A, Slots);
  case NdOp::INT_ADD: {
    if (Values.isConstant(N.B) &&
        Values.node(N.A).Kind != ValueKind::Operation && isCheap(N.A, Slots))
      return true;
    // An element of what a variable points to is written as one each time,
    // `p[i]`. A value a slot was just given is that slot's variable itself.
    if (!ElementWidths)
      return false;
    const std::optional<ElementAddress> At = elementAddress(
        Values, V, [&](Value X) { return elementBytes(pointee(X)); },
        [&](Value X) { return isNamed(X); });
    const auto Plain = [&](Value X) { return isNamed(X) || isCheap(X, Slots); };
    return At && Plain(At->Base) && (At->Index == NoValue || Plain(At->Index));
  }
  case NdOp::INT_MULT:
  case NdOp::INT_LEFT: {
    // And so is the count of such elements, which is their index there.
    const std::optional<uint64_t> By = Values.asConstant(N.B);
    if (!By || *By > 8)
      return false;
    const uint64_t Width = N.Opcode == NdOp::INT_MULT ? *By : 1ull << *By;
    return llvm::isPowerOf2_64(Width) && (ElementWidths & Width) != 0 &&
           isCheap(N.A, Slots);
  }
  default:
    return false;
  }
}

void FunctionPrinter::address(uint64_t Address, bool Whole) {
  // A function's address is the address C takes of it.
  if (const std::string *Function = Names.pointedFunction(Image, Address)) {
    Out->push_back('&');
    Out->append(*Function);
    return;
  }
  if (const std::string *Import = Names.importAt(Address)) {
    // A stub of an import stands for the import. The slot the loader puts
    // the import's address in is a pointer of its own.
    Out->append(isImportSlot(Address) ? "&__imp_" : "&");
    Out->append(*Import);
    return;
  }
  // A string is quoted where its address is the whole operand; inside an
  // expression the address stays an address.
  if (Whole)
    if (const std::string &Text = quoted(Address); !Text.empty()) {
      Out->append(Text);
      return;
    }
  Out->append("&g_");
  hex(Address);
}

static void appendQuoted(std::string &Text, llvm::StringRef Characters) {
  Text.push_back('"');
  for (const char C : Characters.take_front(fast::limits::kMaxQuotedString)) {
    switch (C) {
    case '\n':
      Text.append("\\n");
      break;
    case '\t':
      Text.append("\\t");
      break;
    case '\r':
      Text.append("\\r");
      break;
    case '"':
      Text.append("\\\"");
      break;
    case '\\':
      Text.append("\\\\");
      break;
    default:
      Text.push_back(C);
      break;
    }
  }
  if (Characters.size() > fast::limits::kMaxQuotedString)
    Text.append("...");
  Text.push_back('"');
}

const std::string &FunctionPrinter::quoted(uint64_t Address) {
  static const std::string None;
  if (!isAddressKey(Address))
    return None;
  const auto [Known, New] = Quoted.try_emplace(Address);
  std::string &Text = Known->second;
  if (!New)
    return Text;
  // Where the image's numbers are told to be addresses, one that names a place
  // among code has said that no code is there.
  const llvm::StringRef Characters =
      stringAt(Image, Address, /*AmongCode=*/Names.Fixed != nullptr);
  if (Characters.empty())
    return Text;
  appendQuoted(Text, Characters);
  return Text;
}

const std::string &FunctionPrinter::stringOf(Value V) {
  static const std::string None;
  const ValueNode &N = Values.node(V);
  // Where the image's numbers are told to be addresses, one that was not has
  // the value of a string's address by chance.
  return Names.Fixed && N.Aux != ValueGraph::IsAddress
             ? None
             : quoted(Values.constantBits(V));
}

FunctionPrinter::Shown FunctionPrinter::typed(unsigned Size,
                                              unsigned Prec) const {
  Shown T;
  T.Bytes = static_cast<uint8_t>(std::min(naturalBytes(Size), 255u));
  // C widens the types narrower than int to int.
  T.Signed = Size <= 2;
  T.Prec = static_cast<uint8_t>(Prec);
  return T;
}

FunctionPrinter::Shown FunctionPrinter::entryType(const ValueNode &N,
                                                  unsigned Bytes) const {
  Shown T = typed(Bytes, PrecPrimary);
  if (!SignedParameters.empty() && llvm::is_contained(SignedParameters, N.A) &&
      !padValue(N)) {
    T.Signed = true;
    T.Ext = Extension::Sign;
  }
  return T;
}

FunctionPrinter::Shown FunctionPrinter::literal(uint64_t Bits) {
  if (Bits < 10) {
    decimal(Bits);
  } else {
    Out->append("0x");
    hex(Bits);
  }
  // C gives a literal the first of int, unsigned, long and unsigned long
  // that holds it.
  Shown T;
  T.Literal = true;
  T.Bytes = Bits <= 0xffffffffu ? 4 : 8;
  T.Signed = Bits <= 0x7fffffffu ||
             (Bits > 0xffffffffu && Bits <= 0x7fffffffffffffffu);
  return T;
}

FunctionPrinter::Shown FunctionPrinter::constant(const ValueNode &N,
                                                 bool Whole) {
  const uint64_t Bits = uint64_t(N.A) | (uint64_t(N.B) << 32);
  if (N.Aux == ValueGraph::IsAddress) {
    // An address: a number as wide as a pointer.
    address(Bits, Whole);
    return typed(Registers.AddressBytes, PrecUnary);
  }
  return literal(Bits);
}

bool FunctionPrinter::isImportSlot(uint64_t Address) const {
  // An object file's undefined function has a slot of no bytes that stands
  // for the function, not a pointer to it.
  if (Image.ObjectExternFunctionEntries.count(Address))
    return false;
  return Image.getSegmentFor(Address) && !Image.isCodeAddress(Address);
}

const std::string *FunctionPrinter::importReadAt(const ValueNode &Read) const {
  if (Read.Aux != 0 || Read.Size != Registers.AddressBytes ||
      TempOf[Read.A] != 0)
    return nullptr;
  const std::optional<uint64_t> Slot = Values.asConstant(Read.A);
  if (!Slot)
    return nullptr;
  const std::string *Import = Names.importAt(*Slot);
  return Import && isImportSlot(*Slot) ? Import : nullptr;
}

FunctionPrinter::Shown FunctionPrinter::memory(Value Address, unsigned Size,
                                               uint8_t Space, unsigned Float) {
  const auto Type = [&] {
    if (Float)
      Out->append(floatTypeName(Float));
    else
      type(Size);
  };
  if (Image.Arch == Arch::SPU && !Space) {
    // Addresses are offsets in the SPU local store. Separate host
    // objects for adjacent saves would discard their common base.
    Out->append("*(");
    Type();
    Out->append(" *)__spu_local_store(");
    value(Address, PrecLowest);
    Out->push_back(')');
    return typed(Size, PrecUnary);
  }
  if (Space == 0 && Values.isStack(Address) && TempOf[Address] == 0) {
    const int64_t Offset = Values.stackOffset(Address);
    const auto Slot = SlotBytes.find(Offset);
    if (Slot != SlotBytes.end() && Slot->second.ArgumentInset) {
      const unsigned Inset = Slot->second.ArgumentInset;
      slot(Offset + Inset);
      return typed(Size - Inset, PrecPrimary);
    }
    // Bytes of an array of slots that overlap.
    if (Slot != SlotBytes.end() && Slot->second.Array) {
      const uint64_t Into =
          static_cast<uint64_t>(Offset - Slot->second.Container);
      if (Size == 1 && !Float) {
        slot(Slot->second.Container);
        Out->push_back('[');
        decimal(Into);
        Out->push_back(']');
        return typed(Size, PrecPrimary);
      }
      Out->append("*(");
      Type();
      Out->append(" *)&");
      slot(Slot->second.Container);
      Out->push_back('[');
      decimal(Into);
      Out->push_back(']');
      return typed(Size, PrecUnary);
    }
    // Part of a wider slot: an element of it as an array of this type, or
    // these bytes of it.
    if (Slot != SlotBytes.end() && Slot->second.Inside) {
      const int64_t Container = Slot->second.Container;
      const uint64_t Into = static_cast<uint64_t>(Offset - Container);
      if (Into % Size == 0) {
        Out->append("((");
        Type();
        Out->append(" *)&");
        slot(Container);
        Out->append(")[");
        decimal(Into / Size);
        Out->push_back(']');
        return typed(Size, PrecPrimary);
      }
      Out->append("*(");
      Type();
      Out->append(" *)((uint8_t *)&");
      slot(Container);
      Out->append(" + ");
      decimal(Into);
      Out->push_back(')');
      return typed(Size, PrecUnary);
    }
    // A slot is declared an integer, but one of ten bytes, which is x87's
    // long double: another floating access goes through a pointer of its
    // type.
    const bool Whole = Slot != SlotBytes.end() && Slot->second.Bytes == Size &&
                       (Size == 10 ? Float == 10 : !Float);
    if (!Whole) {
      Out->append("*(");
      Type();
      Out->append(" *)&");
    }
    slot(Offset);
    Shown T = typed(Size, Whole ? PrecPrimary : PrecUnary);
    // A slot the text declares signed reads as the signed number it holds.
    if (Whole && signedSlot(Offset, Slot->second)) {
      T.Signed = true;
      T.Ext = Extension::Sign;
    }
    return T;
  }
  // What a variable the text declares a pointer points to, or an element
  // counted from there.
  if (Space == 0 && (ElementWidths & Size) != 0)
    if (const std::optional<ElementAddress> At =
            elementAt(Address, Size, Float != 0)) {
      if (At->Index == NoValue && At->Distance == 0) {
        Out->push_back('*');
        value(At->Base, PrecUnary);
        return typed(Size, PrecUnary);
      }
      // The variable's text is its name, which binds as tightly as the
      // brackets after it, and so do the brackets of an element that is a
      // pointer itself, but not the star of one.
      const ValueNode &Base = Values.node(At->Base);
      const bool Starred = Base.Kind == ValueKind::Load && !isNamed(At->Base) &&
                           !Values.isStack(Base.A) &&
                           pointee(Base.A) != Pointee::None;
      value(At->Base, Starred ? PrecPrimary : PrecUnary);
      Out->push_back('[');
      // A number beside the index is added to it as wide as an address is,
      // which C does only where the index is.
      if (At->Index != NoValue)
        operand(At->Index, At->Distance ? PrecAdditive : PrecLowest,
                At->Distance ? Need::SignedWide : Need::Signed);
      if (At->Distance) {
        if (At->Index == NoValue)
          Out->append(At->Distance < 0 ? "-" : "");
        else
          Out->append(At->Distance < 0 ? " - " : " + ");
        literal(llvm::AbsoluteValue(At->Distance));
      }
      Out->push_back(']');
      return typed(Size, PrecPrimary);
    }
  // A global of the image read or written whole at its own address is the
  // item IDA names by its width, which C declares of that type: the name
  // stands for the access through a cast of its address.
  if (Space == 0 && TempOf[Address] == 0 &&
      !(UseAssigned && Assigned.count(Address)))
    if (const char *Prefix = widthPrefix(Size, Float))
      if (const ValueNode &N = Values.node(Address);
          N.Kind == ValueKind::Constant && N.Aux == ValueGraph::IsAddress) {
        const uint64_t Bits = uint64_t(N.A) | (uint64_t(N.B) << 32);
        if (!Names.functionAt(Bits) && !Names.importAt(Bits)) {
          Out->append(Prefix);
          Out->push_back('_');
          Out->append(llvm::utohexstr(Bits, /*LowerCase=*/false));
          return typed(Size, PrecPrimary);
        }
      }
  Out->append("*(");
  Type();
  Out->append(" *)");
  if (Space != 0) {
    Out->append(Space == static_cast<uint8_t>(NdMemoryAddressSpace::X86FS)
                    ? "(__fs_base + "
                    : "(__gs_base + ");
    value(Address, PrecAdditive + 1);
    Out->push_back(')');
    return typed(Size, PrecUnary);
  }
  const bool WasAddress = AsAddress;
  AsAddress = true;
  value(Address, PrecUnary);
  AsAddress = WasAddress;
  return typed(Size, PrecUnary);
}

void FunctionPrinter::pointerTo(Value Address, unsigned Size, uint8_t Space) {
  // The address of what the text reads or writes there: what a pointer
  // points to is written with a star, which its address takes away.
  const size_t Begin = Out->size();
  memory(Address, Size, Space);
  if ((*Out)[Begin] == '*')
    Out->erase(Begin, 1);
  else
    Out->insert(Begin, 1, '&');
}

const char *FunctionPrinter::widthPrefix(unsigned Size, unsigned Float) {
  if (Float)
    return Float == 4 ? "flt" : Float == 8 ? "dbl" : nullptr;
  switch (Size) {
  case 1:
    return "byte";
  case 2:
    return "word";
  case 4:
    return "dword";
  case 8:
    return "qword";
  default:
    return nullptr;
  }
}

void FunctionPrinter::slot(int64_t Offset) {
  if (const auto Known = SlotBytes.find(Offset); Known != SlotBytes.end())
    Known->second.Named = true;
  if (const int64_t FrameBase = Function->FrameBase;
      Offset < 0 && FrameBase != 0) {
    // As the listing and IDA name it, `[rbp+var_C]`: by its distance from
    // where the frame pointer points.
    const bool Local = Offset < FrameBase;
    Out->append(Local ? "var_" : "var_s");
    Out->append(llvm::utohexstr(
        static_cast<uint64_t>(Local ? FrameBase - Offset : Offset - FrameBase),
        /*LowerCase=*/false));
  } else if (Offset < 0) {
    Out->append("local_");
    hex(static_cast<uint64_t>(-Offset));
  } else if (Offset == 0 && Registers.LinkRegister == UINT32_MAX) {
    // Where a call puts the address it returns to on the stack, the
    // function starts with the stack pointer at it.
    Out->append("return_address");
  } else {
    Out->append("stack_");
    hex(static_cast<uint64_t>(Offset));
  }
}

bool FunctionPrinter::integerObject(int64_t Offset, uint32_t Room) const {
  return Room <= Registers.AddressBytes && llvm::isPowerOf2_32(Room) &&
         Offset % static_cast<int64_t>(Room) == 0;
}

void FunctionPrinter::declareObjects(std::string &Text, size_t Start) {
  if (ObjectsNamed.empty())
    return;
  llvm::sort(ObjectsNamed);
  ObjectsNamed.erase(llvm::unique(ObjectsNamed), ObjectsNamed.end());
  // Every slot bounds an object, named or not: the registers the function
  // saves for its caller, the guard of the frame and what it returns to.
  std::vector<std::pair<int64_t, unsigned>> Slots;
  Slots.reserve(SlotBytes.size());
  for (const auto &[Offset, Use] : SlotBytes)
    if (Offset < 0)
      Slots.emplace_back(Offset, std::max<unsigned>(Use.Widest, Use.Span));
  llvm::sort(Slots);
  // The names written behind the mark, and whether each is an array's.
  llvm::StringMap<bool> Objects;
  std::string *const WasOut = Out;
  std::string Name;
  int64_t Reach = INT64_MIN;
  for (size_t K = 0, Next = 0; K < ObjectsNamed.size(); ++K) {
    const int64_t Offset = ObjectsNamed[K];
    Name.clear();
    Out = &Name;
    slot(Offset);
    bool &IsArray = Objects[Name];
    for (; Next < Slots.size() && Slots[Next].first <= Offset; ++Next)
      Reach = std::max(Reach, Slots[Next].first + Slots[Next].second);
    // An address inside a slot is no object of its own.
    if (Reach > Offset)
      continue;
    int64_t End = Next < Slots.size() ? Slots[Next].first : 0;
    if (K + 1 < ObjectsNamed.size())
      End = std::min(End, ObjectsNamed[K + 1]);
    if (End - Offset > UINT32_MAX)
      continue;
    const auto Room = static_cast<uint32_t>(End - Offset);
    Declared.push_back({Offset, 0, Room});
    IsArray = !integerObject(Offset, Room);
  }
  Out = WasOut;
  // The name of an array is its address. A mark in front of any other name
  // is a byte of a symbol's own name.
  std::vector<size_t> Removed;
  for (size_t At = Text.find(ObjectAddress, Start); At != std::string::npos;
       At = Text.find(ObjectAddress, At + 1)) {
    const llvm::StringRef Written =
        llvm::StringRef(Text).drop_front(At + 1).take_while(
            [](char C) { return llvm::isAlnum(C) || C == '_'; });
    const auto Known = Objects.find(Written);
    if (Known == Objects.end())
      continue;
    if (Known->second)
      Removed.push_back(At);
    else
      Text[At] = '&';
  }
  if (Removed.empty())
    return;
  size_t To = Removed.front();
  for (size_t K = 0; K < Removed.size(); ++K) {
    const size_t From = Removed[K] + 1;
    const size_t Until = K + 1 < Removed.size() ? Removed[K + 1] : Text.size();
    std::copy(Text.begin() + From, Text.begin() + Until, Text.begin() + To);
    To += Until - From;
  }
  Text.resize(To);
  if (LineMarks)
    for (auto &[Byte, Address] : *LineMarks)
      Byte -= llvm::lower_bound(Removed, Byte) - Removed.begin();
}

FunctionPrinter::Shown FunctionPrinter::cast(size_t Begin, size_t End,
                                             unsigned Size, bool Signed,
                                             const Shown &Was) {
  if (oddBytes(Size)) {
    // C has no type of 3, 5, 6 or 7 bytes: the value is the low bytes of
    // the type it is computed in, cut there with a mask or, read as
    // signed, moved to the top and back.
    const unsigned Natural = naturalBytes(Size);
    const unsigned Shift = (Natural - Size) * 8;
    InsertionScratch.assign(Signed ? "((" : "(");
    if (Signed) {
      typeName(InsertionScratch, Natural, true);
      InsertionScratch.append(")((");
    } else {
      InsertionScratch.push_back('(');
    }
    typeName(InsertionScratch, Natural, false);
    InsertionScratch.append(")(");
    Out->insert(Begin, InsertionScratch);
    // The text moved right by what was put before it.
    End += InsertionScratch.size();
    if (Signed) {
      Out->insert(End, ") << " + std::to_string(Shift) + ") >> " +
                           std::to_string(Shift) + ")");
    } else {
      std::string Mask = ") & 0x";
      for (unsigned I = 0; I < Size * 2; ++I)
        Mask.push_back('f');
      Mask.push_back(')');
      Out->insert(End, Mask);
    }
    Shown T = typed(Size, PrecPrimary);
    T.Signed = Signed;
    T.Ext = Signed ? Extension::Sign : Extension::Zero;
    return T;
  }
  InsertionScratch.assign(1, '(');
  typeName(InsertionScratch, Size, Signed);
  InsertionScratch.push_back(')');
  // In parentheses when its outermost operator binds less than the cast.
  if (Was.Prec < PrecUnary) {
    Out->insert(End, 1, ')');
    InsertionScratch.push_back('(');
  }
  Out->insert(Begin, InsertionScratch);
  Shown T = typed(Size, PrecUnary);
  T.Signed = Signed || Size <= 2;
  T.Ext = Signed ? Extension::Sign : Extension::Zero;
  return T;
}

FunctionPrinter::Shown FunctionPrinter::fit(size_t At, unsigned Size, Need N,
                                            const Shown &T) {
  bool Fits = true, Signed = false;
  switch (N) {
  case Need::Bytes:
    break;
  case Need::Number:
    Fits = T.Ext != Extension::Dirty;
    break;
  case Need::Zero:
    Fits = T.Ext == Extension::Zero;
    break;
  case Need::Wide:
    Fits = T.Bytes >= naturalBytes(Size);
    break;
  case Need::FlagWidth:
    // Bytes describes the promoted type. An unsigned byte or halfword
    // promotes to signed int, which need not be the width of the operand.
    Fits = T.Bytes == Size && !T.Signed && T.Ext == Extension::Zero;
    break;
  case Need::Signed:
    // A signed type that holds an unsigned reading of the value holds the
    // signed one too.
    Fits = T.Ext == Extension::Sign ||
           (T.Ext == Extension::Zero && T.Signed && T.Bytes == Size);
    Signed = true;
    break;
  case Need::SignedWide:
    Fits = T.Signed && T.Bytes == Size && T.Ext != Extension::Dirty;
    Signed = true;
    break;
  }
  return Fits ? T : cast(At, Out->size(), Size, Signed, T);
}

FunctionPrinter::Shown FunctionPrinter::operand(Value V, unsigned Parent,
                                                Need N) {
  const ValueNode &Node = Values.node(V);
  const bool Named = TempOf[V] != 0 || (UseAssigned && Assigned.count(V) != 0);
  if ((N == Need::Signed || N == Need::SignedWide) && !Named &&
      Node.Kind == ValueKind::Constant && Node.Aux != ValueGraph::IsAddress &&
      Node.Size <= 8) {
    // A constant in a signed operation reads as the signed number.
    const unsigned Shift = 64 - Node.Size * 8;
    const int64_t Number =
        static_cast<int64_t>(Values.constantBits(V) << Shift) >> Shift;
    if (Number >= 0)
      return literal(static_cast<uint64_t>(Number));
    // In decimal: C gives a decimal literal a signed type, a hexadecimal
    // one an unsigned type where it fits, which a minus sign would not
    // make negative.
    const uint64_t Magnitude = uint64_t(0) - static_cast<uint64_t>(Number);
    // C types the positive token before applying unary minus. The
    // magnitude of the most negative int64_t has no signed decimal type.
    if (Number == INT64_MIN)
      Out->append("(-9223372036854775807LL - 1LL)");
    else {
      Out->push_back('-');
      decimal(Magnitude);
    }
    Shown T;
    T.Literal = true;
    T.Bytes = Magnitude <= 0x7fffffffu ? 4 : 8;
    T.Signed = true;
    T.Ext = Extension::Sign;
    T.Prec = PrecUnary;
    return T;
  }
  const size_t At = Out->size();
  // One cast both cuts the low bytes and gives them the required type.
  if ((N == Need::Signed || N == Need::SignedWide ||
       (N == Need::FlagWidth && Node.Size < naturalBytes(Node.Size))) &&
      !Named && Node.Kind == ValueKind::Operation &&
      Node.Opcode == NdOp::SUBBYTES && Values.constantBits(Node.B) == 0 &&
      (Node.Size == 1 || Node.Size == 2 || Node.Size == 4 || Node.Size == 8)) {
    const Shown T = value(Node.A, PrecUnary, lowWanted(Node.Size));
    return cast(At, Out->size(), Node.Size, N != Need::FlagWidth, T);
  }
  return fit(At, Node.Size, N, value(V, Parent));
}

namespace {

/// A count or a mask can bound an unsigned operand even when the
/// operation that uses it is wider.
uint64_t unsignedBound(const ValueGraph &Values, Value V) {
  // A shift count may be a small literal in an operation as wide as
  // the two halves of a dividend together.
  if (Values.isConstant(V))
    return Values.constantBits(V);
  if (Values.isOperation(V, NdOp::INT_AND)) {
    const ValueNode &Mask = Values.node(V);
    for (Value Side : {Mask.A, Mask.B})
      if (Values.isConstant(Side))
        return Values.constantBits(Side);
  }
  return UINT64_MAX;
}

/// Width of the input before promotion, including any sign bit. A
/// word can still have type int after its extension disappears in C.
unsigned promotedBits(const ValueGraph &Values, Value V, bool Signed) {
  if (Values.isOperation(V, Signed ? NdOp::INT_SEXT : NdOp::INT_ZEXT))
    V = Values.node(V).A;
  const unsigned Bits = Values.node(V).Size * 8u;
  if (!Signed)
    if (const auto Bound = unsignedBound(Values, V); Bound != UINT64_MAX)
      return std::min<unsigned>(Bits, llvm::bit_width(Bound));
  return Bits;
}

/// The type C computes in for operands of these two types.
template <typename ShownT> ShownT usual(const ShownT &L, const ShownT &R) {
  ShownT T;
  T.Bytes = std::max(L.Bytes, R.Bytes);
  T.Signed = L.Bytes > R.Bytes   ? L.Signed
             : R.Bytes > L.Bytes ? R.Signed
                                 : L.Signed && R.Signed;
  return T;
}

} // namespace

FunctionPrinter::Shown FunctionPrinter::arithmetic(
    const char *Operator, unsigned Prec, Value L, Value R, unsigned Parent,
    unsigned Size, NdOp Opcode, uint64_t Literal, bool Address, Value Bare) {
  const bool Wrapped = Prec < Parent;
  if (Wrapped)
    Out->push_back('(');
  const size_t AtL = Out->size();
  // Of operands wider than what is wanted no more is, either.
  const auto Wanted = [&](Value X) {
    return Values.node(X).Size > Size ? Size : 0u;
  };
  Shown TL = Bare != NoValue && L == Bare ? value(L, Prec)
                                          : numberOperand(L, Prec, Wanted(L));
  const size_t EndL = Out->size();
  Out->push_back(' ');
  Out->append(Operator);
  Out->push_back(' ');
  const size_t AtR = Out->size();
  Shown TR;
  if (R != NoValue) {
    TR = Bare != NoValue && R == Bare ? value(R, Prec + 1)
                                      : numberOperand(R, Prec + 1, Wanted(R));
  } else if (Address) {
    address(Literal, /*Whole=*/false);
    TR = typed(Registers.AddressBytes, PrecUnary);
  } else {
    TR = literal(Literal);
  }
  // C computes in the wider of the two types. Where both are narrower than
  // the value, one takes the value's type: not a literal, when the other
  // can.
  const unsigned Natural = naturalBytes(Size);
  const auto Widen = [&](unsigned Bytes) {
    if (TL.Literal && !TR.Literal)
      TR = cast(AtR, Out->size(), Bytes, false, TR);
    else
      TL = cast(AtL, EndL, Bytes, false, TL);
  };
  if (TL.Bytes < Natural && TR.Bytes < Natural) {
    Widen(Size);
  } else if (Opcode == NdOp::INT_MULT && usual(TL, TR).Signed) {
    // Two unsigned words promote to int but their product may not fit
    // in it. When either factor includes a sign bit the product can
    // use all the bits counted below, including the sign.
    const bool LeftSigned = TL.Ext == Extension::Sign;
    const bool RightSigned = TR.Ext == Extension::Sign;
    const unsigned Bytes = std::max(TL.Bytes, TR.Bytes);
    const unsigned Bits = promotedBits(Values, L, LeftSigned) +
                          promotedBits(Values, R, RightSigned);
    if (TL.Ext == Extension::Dirty || TR.Ext == Extension::Dirty ||
        Bits > Bytes * 8u ||
        (Bits == Bytes * 8u && !LeftSigned && !RightSigned))
      Widen(Bytes);
  }
  Shown T = usual(TL, TR);
  // A signed parameter can make both operands signed. The machine keeps
  // the low bits on overflow, even when a following comparison tests for
  // that overflow. Convert one operand before C does the arithmetic.
  if (T.Signed && T.Bytes == Size && !SignedParameters.empty() &&
      (Opcode == NdOp::INT_ADD || Opcode == NdOp::INT_SUB ||
       Opcode == NdOp::INT_MULT)) {
    TL = cast(AtL, EndL, Size, false, TL);
    T = usual(TL, TR);
  }
  const bool LeftZero = TL.Ext == Extension::Zero;
  const bool RightZero = TR.Ext == Extension::Zero;
  // Bits of numbers that are not negative stay so under these.
  const bool StaysZero = Opcode == NdOp::INT_AND ? LeftZero || RightZero
                                                 : (Opcode == NdOp::INT_OR ||
                                                    Opcode == NdOp::INT_XOR) &&
                                                       LeftZero && RightZero;
  if (StaysZero)
    T.Ext = Extension::Zero;
  else if (T.Bytes > Size)
    T.Ext = Extension::Dirty;
  else
    T.Ext = T.Signed ? Extension::Sign : Extension::Zero;
  if (Wrapped)
    Out->push_back(')');
  T.Prec = static_cast<uint8_t>(Wrapped ? PrecPrimary : Prec);
  return T;
}

bool FunctionPrinter::laidOutAsElse(uint32_t Kept, uint32_t Taken) const {
  // Blocks are numbered as their instructions lie. The taken way lies
  // after the kept one, and the block that ends right where it starts
  // belongs to the kept way and jumps on past that start: over the taken
  // way, to where the two meet or to where the function ends.
  if (Kept >= Taken || !Graph->dominates(Kept, Taken - 1))
    return false;
  const Block &B = Graph->Blocks[Taken - 1];
  return B.CaseCount == 0 && B.Next == NoBlock && B.Taken != NoBlock &&
         B.Taken > Taken;
}

bool FunctionPrinter::readBefore(Value First, Value Second) const {
  // Values are numbered as the code makes them, so the lower of two that
  // are read from memory, or that hold such reads, was read first. A
  // register, a number and a call's result are not read from anywhere, and
  // beside one the operands stand as the code has them: but a parameter
  // the function keeps in a slot is that variable, read where the function
  // starts.
  const auto Read = [&](Value V) {
    if (V >= Reads.size())
      return false;
    if (Reads[V] & ReadsMemory)
      return true;
    const ValueNode *N = &Values.node(V);
    if (N->Kind == ValueKind::Operation &&
        (N->Opcode == NdOp::SUBBYTES || N->Opcode == NdOp::INT_ZEXT ||
         N->Opcode == NdOp::INT_SEXT))
      N = &Values.node(N->A);
    return N->Kind == ValueKind::Entry &&
           llvm::is_contained(llvm::make_first_range(Homes), N->A);
  };
  return First < Second && Read(First) && Read(Second);
}

bool FunctionPrinter::readsUpdated(Value V) const {
  if (const uint32_t Name = TempOf[V]) {
    // What the slot was given just before is read as the slot.
    return Name >= HeldBase && Held[Name - HeldBase].Address == UpdatedAt &&
           Held[Name - HeldBase].Size == UpdatedBytes;
  }
  const ValueNode &N = Values.node(V);
  if (N.Kind == ValueKind::Load)
    return N.Aux == 0 && N.A == UpdatedAt && N.Size == UpdatedBytes;
  // A parameter the function keeps in the slot.
  return N.Kind == ValueKind::Entry && Values.isStack(UpdatedAt) &&
         llvm::is_contained(Homes, std::pair<uint32_t, int64_t>(
                                       N.A, Values.stackOffset(UpdatedAt)));
}

llvm::StringRef FunctionPrinter::pointerType(Pointee To) {
  switch (To) {
  case Pointee::None:
    break;
  case Pointee::Nothing:
    return "void *";
  case Pointee::Byte:
    return "uint8_t *";
  case Pointee::Integer2:
    return "uint16_t *";
  case Pointee::Integer4:
    return "uint32_t *";
  case Pointee::Integer8:
    return "uint64_t *";
  case Pointee::Float4:
    return "float *";
  case Pointee::Float8:
    return "double *";
  case Pointee::Strings:
    return "uint8_t **";
  case Pointee::Pointers:
    return "void **";
  default:
    return fast::pointerTo(recordOf(To));
  }
  return "";
}

FunctionPrinter::Pointee FunctionPrinter::wordPointee(Pointee Of) {
  return Of == Pointee::Strings    ? Pointee::Byte
         : Of == Pointee::Pointers ? Pointee::Nothing
                                   : Pointee::None;
}

unsigned FunctionPrinter::elementBytes(Pointee To) const {
  switch (To) {
  case Pointee::None:
  case Pointee::Nothing:
    break;
  case Pointee::Byte:
    return 1;
  case Pointee::Integer2:
    return 2;
  case Pointee::Integer4:
  case Pointee::Float4:
    return 4;
  case Pointee::Integer8:
  case Pointee::Float8:
    return 8;
  case Pointee::Strings:
  case Pointee::Pointers:
    return Registers.AddressBytes;
  default:
    break;
  }
  return 0;
}

bool FunctionPrinter::isElement(Pointee To, unsigned Size, bool Float) const {
  return elementBytes(To) == Size &&
         Float == (To == Pointee::Float4 || To == Pointee::Float8);
}

FunctionPrinter::Pointee FunctionPrinter::pointee(Value V) const {
  if (RegisterPointers.empty() && !SlotPointers)
    return Pointee::None;
  // A value the text reads as the slot it was just stored in is that
  // slot's variable.
  if (const uint32_t Name = TempOf[V]; Name >= HeldBase) {
    const auto Slot = SlotBytes.find(Held[Name - HeldBase].Offset);
    return Slot != SlotBytes.end() ? Slot->second.Points : Pointee::None;
  }
  // What the value is says so for most at once; only one that is such a
  // variable is asked whether the text gave it a name of its own.
  if (const ValueKind Kind = Values.node(V).Kind;
      Kind != ValueKind::Load && Kind != ValueKind::Entry)
    return Pointee::None;
  const Pointee To = readPointee(V);
  return To == Pointee::None || isNamed(V) ? Pointee::None : To;
}

FunctionPrinter::Pointee FunctionPrinter::readPointee(Value V) const {
  const ValueNode &N = Values.node(V);
  if (N.Kind == ValueKind::Entry) {
    // The register as a block was entered with it.
    const Pointee To = registerPointee(N.A);
    return To == Pointee::None || padValue(N) ? Pointee::None : To;
  }
  if (N.Kind != ValueKind::Load || N.Aux != 0 ||
      N.Size != Registers.AddressBytes)
    return Pointee::None;
  if (!Values.isStack(N.A))
    return pointeeAt(N.A);
  const auto Slot = SlotBytes.find(Values.stackOffset(N.A));
  return Slot != SlotBytes.end() ? Slot->second.Points : Pointee::None;
}

FunctionPrinter::Pointee FunctionPrinter::pointeeAt(Value Address) const {
  if (!PointersToPointers)
    return Pointee::None;
  const std::optional<ElementAddress> At =
      elementAt(Address, Registers.AddressBytes, /*Float=*/false);
  return At ? wordPointee(pointee(At->Base)) : Pointee::None;
}

std::optional<ElementAddress>
FunctionPrinter::elementAt(Value Address, unsigned Size, bool Float) const {
  return elementAddress(
      Values, Address,
      [&](Value V) { return isElement(pointee(V), Size, Float) ? Size : 0; },
      [&](Value V) { return isNamed(V); });
}

bool FunctionPrinter::pointerText(Value V) const {
  if (pointee(V) != Pointee::None)
    return true;
  return Values.isStack(V) && TempOf[V] == 0 &&
         !(UseAssigned && Assigned.count(V)) &&
         !(V < FloatOf.size() && FloatOf[V]);
}

void FunctionPrinter::pointerValue(Value V, Pointee To) {
  // C takes a pointer to nothing told for any other, and any other for it;
  // the text takes one to bytes for it too.
  const auto Moves = [](Pointee Of) {
    return Of == Pointee::Nothing || Of == Pointee::Byte;
  };
  if (pointerText(V))
    if (const Pointee From = pointee(V);
        From == Pointee::None || From == To || From == Pointee::Nothing ||
        To == Pointee::Nothing || (Moves(From) && Moves(To))) {
      value(V, PrecLowest);
      return;
    }
  const ValueNode &N = Values.node(V);
  if (const std::optional<uint64_t> Number = Values.asConstant(V)) {
    // Nothing, as a pointer.
    if (*Number == 0) {
      Out->push_back('0');
      return;
    }
    // The characters of a string.
    if (To == Pointee::Byte && !isNamed(V) && !quoted(*Number).empty()) {
      Out->append(quoted(*Number));
      return;
    }
    // Where a pointer points in an image that no loader moves.
    if (Names.Fixed && !isNamed(V) && Names.Fixed->isMapped(*Number)) {
      address(*Number, /*Whole=*/true);
      return;
    }
  }
  // Such a variable moved. C moves a pointer to bytes, and GNU C one to
  // nothing told, as the machine moves the address, by a number of bytes, and
  // one to anything wider by a number of those.
  const auto Moved = [&](Value X) {
    const Pointee Of = pointee(X);
    return Moves(To) ? Moves(Of) : Of == To;
  };
  std::optional<ElementAddress> At;
  if (isNamed(V) || N.Kind != ValueKind::Operation ||
      N.Opcode != NdOp::INT_ADD || N.B == NoValue) {
  } else if (!Moves(To)) {
    At = elementAddress(
        Values, V, [&](Value X) { return Moved(X) ? elementBytes(To) : 0; },
        [&](Value X) { return isNamed(X); });
  } else if (const bool Left = Moved(N.A); Left != Moved(N.B)) {
    At = {Left ? N.A : N.B, Left ? N.B : N.A};
    // Moved back by a constant with its top bit set, as an addition of one
    // reads as a subtraction.
    if (Values.isConstant(At->Index) && Values.node(At->Index).Size <= 8 &&
        Values.node(At->Index).Aux == ValueGraph::NotAddress &&
        TempOf[At->Index] == 0 && Values.signedConstant(At->Index) < 0) {
      At->Distance = Values.signedConstant(At->Index);
      At->Index = NoValue;
    }
  }
  if (At) {
    value(At->Base, PrecAdditive);
    if (At->Index != NoValue) {
      Out->append(" + ");
      operand(At->Index, PrecAdditive + 1, Need::Signed);
    }
    if (At->Distance) {
      Out->append(At->Distance < 0 ? " - " : " + ");
      literal(llvm::AbsoluteValue(At->Distance));
    }
    return;
  }
  if (pointerLoad(V, To))
    return;
  Out->push_back('(');
  Out->append(pointerType(To).rtrim(' '));
  Out->push_back(')');
  value(V, PrecUnary);
}

/// How many operands of an operation of \p Op it reads as signed numbers,
/// whole: both sides of a signed comparison or division, the value a sign
/// extension or an arithmetic shift takes.
static unsigned signedOperands(NdOp Op) {
  switch (Op) {
  case NdOp::INT_SLESS:
  case NdOp::INT_SLESSEQUAL:
  case NdOp::INT_SDIV:
  case NdOp::INT_SREM:
    return 2;
  case NdOp::INT_SEXT:
  case NdOp::INT_ASHR:
    return 1;
  default:
    return 0;
  }
}

void FunctionPrinter::signedRead(Value V) {
  SignedSeen[V] |= SeenSigned;
  const ValueNode &N = Values.node(V);
  if (N.Kind != ValueKind::Load || N.Aux != 0 || !Values.isStack(N.A))
    return;
  const int64_t Offset = Values.stackOffset(N.A);
  if (Offset >= 0)
    return;
  // The load made the slot's entry.
  SlotBytes.find(Offset)->second.SignedRead = true;
  SignedSlotRead = true;
}

void FunctionPrinter::slotSignedness(const FunctionGraph &G,
                                     const FunctionBody &B,
                                     const FunctionFlow &Fl) {
  // A slot is declared signed only where something reads it as a signed
  // number, used or not: without such a reading, which the scans of the
  // function's values and stores look for, none is.
  if (!SignedSlotRead)
    return;
  // An operation reads a slot's value after the value is made: none that
  // counts reads one made before the first value read from or stored in a
  // slot that may be declared signed.
  Value Lowest = UINT32_MAX;
  for (const auto &[Offset, Use] : SlotBytes)
    if (Use.SignedRead && integerVariable(Offset, Use))
      Lowest = std::min(Lowest, Use.FirstValue);
  if (Lowest == UINT32_MAX)
    return;
  const size_t Nodes = Values.size();
  const ValueNode *const Node = Values.nodes().data();
  uint8_t *const Seen = SignedSeen.data();
  llvm::sort(StoredIn);
  // What the statements and the cells blocks leave for later ones are made
  // of: every value the text can show. A comparison nothing uses, as the
  // flags each comparison of the machine sets, says nothing.
  const auto Root = [&](Value X) {
    if (X >= Lowest && X < Nodes)
      Seen[X] |= SeenLive;
  };
  for (const Statement &S : B.Statements) {
    Root(S.A);
    Root(S.B);
    for (Value X : B.operands(S))
      Root(X);
  }
  for (uint32_t Id : G.Order)
    for (const CellValue &Left : B.outs(B.Blocks[Id]))
      if (Left.V >= Lowest && Fl.liveOut(Id, Left.Cell))
        Root(Left.V);
  // Operands predate the values made of them: one scan from the last value
  // back reaches every value the text can show.
  for (Value V = static_cast<Value>(Nodes); V-- > Lowest;) {
    if (!(Seen[V] & SeenLive))
      continue;
    const ValueNode &N = Node[V];
    switch (N.Kind) {
    case ValueKind::Load:
      Root(N.A);
      continue;
    case ValueKind::Piece:
      Root(N.A);
      Root(N.B);
      continue;
    case ValueKind::Operation:
      Root(N.A);
      Root(N.B);
      Root(N.C);
      break;
    default:
      continue;
    }
    // How the operation reads a slot's whole value as a number: both sides
    // of a comparison or a division, the value an extension or a shift
    // takes.
    bool Signed = false, Unsigned = false, Both = false;
    switch (N.Opcode) {
    case NdOp::INT_SLESS:
    case NdOp::INT_SLESSEQUAL:
    case NdOp::INT_SDIV:
    case NdOp::INT_SREM:
      Signed = Both = true;
      break;
    case NdOp::INT_LESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_DIV:
    case NdOp::INT_REM:
      Unsigned = Both = true;
      break;
    case NdOp::INT_SEXT:
    case NdOp::INT_ASHR:
      Signed = true;
      break;
    case NdOp::INT_ZEXT:
    case NdOp::INT_RIGHT:
      Unsigned = true;
      break;
    default:
      break;
    }
    if (!Signed && !Unsigned)
      continue;
    const auto Count = [&](int64_t Offset, unsigned Size) {
      const auto Use = SlotBytes.find(Offset);
      if (Use == SlotBytes.end() || Use->second.Bytes != Size)
        return;
      uint16_t &Reads =
          Signed ? Use->second.SignedReads : Use->second.UnsignedReads;
      Reads = static_cast<uint16_t>(std::min<unsigned>(Reads + 1, 0xFFFF));
    };
    for (const Value X : {N.A, Both ? N.B : NoValue}) {
      if (X == NoValue)
        continue;
      const ValueNode &Read = Values.node(X);
      if (Read.Kind == ValueKind::Load && Read.Aux == 0 &&
          Values.isStack(Read.A))
        Count(Values.stackOffset(Read.A), Read.Size);
      if (Seen[X] & SeenStored)
        for (auto It = llvm::lower_bound(
                 StoredIn, std::pair<Value, int64_t>(X, INT64_MIN));
             It != StoredIn.end() && It->first == X; ++It)
          Count(It->second, Read.Size);
    }
  }
}

bool FunctionPrinter::integerVariable(int64_t Offset, const SlotUse &Use) {
  // A variable of the frame below where the function found the stack
  // pointer, one the body declares or a parameter the function keeps there,
  // which the heading declares as the slot; nothing but a variable of one of
  // C's integer widths.
  return Offset < 0 && Use.Points == Pointee::None && !Use.Array &&
         !Use.Inside && !Use.Span &&
         (Use.Bytes == 1 || Use.Bytes == 2 || Use.Bytes == 4 || Use.Bytes == 8);
}

bool FunctionPrinter::signedSlot(int64_t Offset, const SlotUse &Use) const {
  return Use.SignedReads && !Use.UnsignedReads && integerVariable(Offset, Use);
}

bool FunctionPrinter::pointerLoad(Value V, Pointee To) {
  // A pointer read from memory that nothing else names is read as one,
  // `*(void **)(p + 0x18)`: a compiler reads it at a displacement from the
  // pointer, as it reads the field the address names, where a number read
  // and then cast is first added to.
  const ValueNode &N = Values.node(V);
  if (N.Kind != ValueKind::Load || N.Aux != 0 ||
      N.Size != Registers.AddressBytes || TempOf[V] != 0 ||
      (UseAssigned && Assigned.count(V)) || Values.isStack(N.A) ||
      (Values.isConstant(N.A) &&
       Values.node(N.A).Aux == ValueGraph::IsAddress) ||
      pointee(V) != Pointee::None)
    return false;
  Out->append("*(");
  Out->append(pointerType(To));
  Out->append("*)");
  const bool WasAddress = AsAddress;
  AsAddress = true;
  value(N.A, PrecUnary);
  AsAddress = WasAddress;
  return true;
}

FunctionPrinter::Shown FunctionPrinter::integerAssignment(Value V,
                                                          unsigned Prec) {
  return Image.AArch64LinuxKernel ? numberOperand(V, Prec) : value(V, Prec);
}

FunctionPrinter::Shown FunctionPrinter::numberOperand(Value V, unsigned Prec,
                                                      unsigned Low) {
  // A pointer of C, as the machine computes on it: a number as wide as an
  // address. C moves a pointer to a slot wider than a byte by whole slots
  // and takes no bits of a pointer, and a pointer moved as the machine's
  // address would not wrap where the machine's does.
  if (!pointerText(V))
    return value(V, Prec, Low);
  if (!Values.isStack(V)) {
    Out->push_back('(');
    type(Registers.AddressBytes);
    Out->push_back(')');
    value(V, PrecUnary);
    return typed(Registers.AddressBytes, PrecUnary);
  }
  const auto Slot = SlotBytes.find(Values.stackOffset(V));
  const bool Inside = Slot != SlotBytes.end() && Slot->second.Inside;
  Out->push_back('(');
  type(Registers.AddressBytes);
  Out->push_back(')');
  // Under a cast, the bytes of a wider slot are one operand.
  if (Inside)
    Out->push_back('(');
  value(V, Inside ? PrecLowest : PrecUnary);
  if (Inside)
    Out->push_back(')');
  return typed(Registers.AddressBytes, PrecUnary);
}

FunctionPrinter::Shown FunctionPrinter::value(Value V, unsigned Parent,
                                              unsigned Low) {
  // With the stack protector left out the guard is intact: the kept copy
  // and the guard do not differ.
  if (Protected && Touches[V] == IntactZero)
    return literal(0);
  // A floating value read as an integer: its bits, which a temp declared
  // as bits holds as they are.
  if (V < FloatOf.size() && FloatOf[V] && TempOf[V] &&
      BitTemps.count(TempOf[V])) {
    temp(TempOf[V]);
    return typed(Values.node(V).Size, PrecPrimary);
  }
  if (V < FloatOf.size() && FloatOf[V]) {
    const unsigned Bytes = Values.node(V).Size;
    Out->append("__builtin_bit_cast(");
    type(Bytes);
    Out->append(", ");
    floatValue(V, PrecLowest, FloatOf[V]);
    Out->push_back(')');
    return typed(Bytes, PrecPrimary);
  }
  if (const uint32_t Name = TempOf[V]) {
    // A value the text reads as the slot it was just stored in reads as
    // the slot's type.
    if (Name >= HeldBase) {
      const HeldValue &Slot = Held[Name - HeldBase];
      return memory(Slot.Address, Slot.Size, /*Space=*/0);
    }
    temp(Name);
    return typed(Values.node(V).Size, PrecPrimary);
  }
  if (UseAssigned)
    if (const auto Register = Assigned.find(V); Register != Assigned.end()) {
      cellName(Register->second - 1);
      return typed(Registers.cellBytes(Register->second - 1), PrecPrimary);
    }
  return body(V, Parent, Low);
}

FunctionPrinter::Shown FunctionPrinter::body(Value V, unsigned Parent,
                                             unsigned Low) {
  // A sum binds tighter than a shift in C. Group both the shifted
  // value and the count so that e.g. (x - 1) << n is unambiguous.
  constexpr unsigned ShiftOperand = PrecAdditive + 1;
  const ValueNode &N = Values.node(V);
  switch (N.Kind) {
  case ValueKind::None:
    Out->append("__none");
    return typed(8, PrecPrimary);
  case ValueKind::Constant:
    return constant(N, Parent == PrecLowest);
  case ValueKind::Stack: {
    const int64_t Offset = Values.stackOffset(V);
    if (const uint32_t After = Values.stackAfter(V)) {
      const auto &Call = Body->Unknowns[After - 1];
      const int64_t Delta = Offset - Call.Offset;
      if (Delta)
        Out->push_back('(');
      Out->append("__stack_after_call(0x");
      hex(Call.At);
      Out->push_back(')');
      if (Delta) {
        Out->append(Delta < 0 ? " - " : " + ");
        decimal(Delta < 0 ? -static_cast<uint64_t>(Delta) : Delta);
        Out->push_back(')');
      }
      return typed(N.Size, PrecPrimary);
    }
    if (Image.Arch == Arch::SPU) {
      if (Offset)
        Out->push_back('(');
      Out->append("__spu_entry_word(");
      decimal(spu::kStackRegister);
      Out->append(", 0)");
      if (Offset) {
        Out->append(Offset < 0 ? " - 0x" : " + 0x");
        hex(Offset < 0 ? -static_cast<uint64_t>(Offset) : Offset);
        Out->push_back(')');
      }
      return typed(N.Size, PrecPrimary);
    }
    const auto Slot = SlotBytes.find(Offset);
    if (Slot != SlotBytes.end() && Slot->second.Array) {
      // The address of bytes of an array of slots that overlap.
      Out->push_back('&');
      slot(Slot->second.Container);
      Out->push_back('[');
      decimal(static_cast<uint64_t>(Offset - Slot->second.Container));
      Out->push_back(']');
      return typed(N.Size, PrecUnary);
    }
    if (Slot != SlotBytes.end() && Slot->second.Inside) {
      // The address of part of a wider slot: its bytes from that one's.
      const bool Wrapped = PrecAdditive < Parent;
      if (Wrapped)
        Out->push_back('(');
      Out->append("(uint8_t *)&");
      slot(Slot->second.Container);
      Out->append(" + ");
      decimal(static_cast<uint64_t>(Offset - Slot->second.Container));
      if (Wrapped)
        Out->push_back(')');
      return typed(N.Size, Wrapped ? PrecPrimary : PrecAdditive);
    }
    // An object the function hands out and does not read or write itself
    // is declared once every slot of the frame is known.
    const bool Object = Offset < 0 && Slot == SlotBytes.end();
    if (Object && !Dry)
      ObjectsNamed.push_back(Offset);
    Out->push_back(Object ? ObjectAddress : '&');
    slot(Offset);
    return typed(N.Size, PrecUnary);
  }
  case ValueKind::Entry:
    entryName(N);
    // A parameter the heading declares narrower is of that type.
    return entryType(N, N.A < ParameterBytes.size() && ParameterBytes[N.A] &&
                                !padValue(N)
                            ? ParameterBytes[N.A]
                            : Registers.cellBytes(N.A));
  case ValueKind::Load: {
    const bool Wrapped = PrecUnary < Parent;
    if (Wrapped)
      Out->push_back('(');
    Shown T;
    if (const std::string *Import = importReadAt(N)) {
      // What the loader put in an import's slot is the import's address.
      Out->push_back('&');
      Out->append(*Import);
      T = typed(N.Size, PrecUnary);
    } else {
      T = memory(N.A, N.Size, N.Aux);
    }
    if (Wrapped) {
      Out->push_back(')');
      T.Prec = PrecPrimary;
    }
    return T;
  }
  case ValueKind::Result:
    // A call its block's test alone reads is written where it is read.
    if (N.B == 0 && llvm::is_contained(CallsInTests, N.A)) {
      const Statement &Call = Body->Statements[N.A];
      callExpression(Call, /*AsBits=*/true);
      return typed(N.Size, PrecPrimary);
    }
    Out->append("__result_");
    decimal(N.A);
    return typed(N.Size, PrecPrimary);
  case ValueKind::Clobbered:
    if (const Statement &By = Body->Statements[N.A];
        By.Kind == StatementKind::Gap) {
      Out->append("__unknown_after(0x");
      hex(By.Address);
      Out->append(", ");
    } else {
      Out->append("__left_by_call(");
    }
    cellName(N.B);
    Out->push_back(')');
    return typed(N.Size, PrecPrimary);
  case ValueKind::Piece: {
    const unsigned Width = Values.node(N.B).Size;
    const unsigned Offset = N.C;
    if (N.Size != 4 && N.Size != 8) {
      Out->append("__with_bytes(");
      if (pointerText(N.A))
        numberOperand(N.A, PrecLowest);
      else
        operand(N.A, PrecLowest, Need::Zero);
      Out->append(", ");
      decimal(Offset);
      Out->append(", ");
      operand(N.B, PrecLowest, Need::Zero);
      Out->push_back(')');
      return typed(N.Size, PrecPrimary);
    }
    // The old value without the bytes replaced, or the new bytes in their
    // place.
    const bool Wrapped = PrecBitOr < Parent;
    if (Wrapped)
      Out->push_back('(');
    const uint64_t All = N.Size == 8 ? ~uint64_t(0) : 0xffffffffu;
    const uint64_t Piece =
        (Width >= 8 ? ~uint64_t(0) : (uint64_t(1) << (Width * 8)) - 1)
        << (Offset * 8);
    Out->push_back('(');
    if (pointerText(N.A))
      numberOperand(N.A, PrecBitAnd);
    else
      operand(N.A, PrecBitAnd, Need::Number);
    Out->append(" & 0x");
    hex(All & ~Piece);
    Out->append(") | ");
    const size_t At = Out->size();
    Shown TN = operand(N.B, Offset ? ShiftOperand : PrecBitOr + 1, Need::Zero);
    if (Offset) {
      // Moved up inside the whole value's type where int would not hold
      // it.
      if ((Offset + Width) * 8 > 31 && TN.Bytes < N.Size)
        cast(At, Out->size(), N.Size, false, TN);
      Out->append(" << ");
      decimal(Offset * 8);
    }
    if (Wrapped)
      Out->push_back(')');
    Shown T = typed(N.Size, Wrapped ? PrecPrimary : PrecBitOr);
    return T;
  }
  case ValueKind::Operation:
    break;
  }

  auto Open = [&](unsigned Prec) {
    const bool Wrapped = Prec < Parent;
    if (Wrapped)
      Out->push_back('(');
    return Wrapped;
  };
  auto Close = [&](bool Wrapped, unsigned Prec, Shown T) {
    if (Wrapped)
      Out->push_back(')');
    T.Prec = static_cast<uint8_t>(Wrapped ? PrecPrimary : Prec);
    T.Literal = false;
    return T;
  };
  // The low bytes of arithmetic come of the low bytes of its operands: where
  // no more are wanted, C computes it in no wider a type. It shifts by less
  // than that type's width only.
  const bool Cut =
      Low && Low < N.Size && ValueGraph::lowOfLow(N.Opcode) &&
      (N.Opcode != NdOp::INT_LEFT ||
       (Values.isConstant(N.B) && Values.constantBits(N.B) < Low * 8u));
  const unsigned Size = Cut ? Low : N.Size;
  // What C makes of an operation computed in the type \p T of a value of
  // the operation's width.
  auto Computed = [&](Shown T) {
    T.Ext = T.Bytes > Size ? Extension::Dirty
            : T.Signed     ? Extension::Sign
                           : Extension::Zero;
    return T;
  };
  // The two operands of an operation that gives the same either way round,
  // as the text writes them: two that are read from variables or memory in
  // the order the code read them, which is the order the source had them
  // in, since a compiler that does not reorder reads the left one first.
  // The sums an address is made of keep the order the code has, base
  // first, and what an assignment gives back to the variable it read keeps
  // that variable first: `x = x + y`.
  const bool InAddress = AsAddress;
  // Only sums are of the address itself: what another operation is made
  // of is a number the address is counted from.
  struct Restore {
    bool &Flag;
    const bool Was;
    ~Restore() { Flag = Was; }
  } RestoreAddress{AsAddress, InAddress};
  if (N.Opcode != NdOp::INT_ADD)
    AsAddress = false;
  const auto Ordered = [&]() -> std::pair<Value, Value> {
    if (InAddress || Values.isConstant(N.A) || Values.isConstant(N.B))
      return {N.A, N.B};
    if (V == UpdatedWith) {
      if (readsUpdated(N.A))
        return {N.A, N.B};
      if (readsUpdated(N.B))
        return {N.B, N.A};
    }
    return readBefore(N.B, N.A) ? std::pair<Value, Value>{N.B, N.A}
                                : std::pair<Value, Value>{N.A, N.B};
  };
  const unsigned Natural = naturalBytes(Size);
  // C leaves a shift by the width it computes in, or by more, undefined,
  // where the operation leaves nothing of the value, or only its sign.
  // Below that width the two agree, also for a value narrower than C
  // computes in. A count that is not known to be smaller is tested first:
  // the text says "count < width ? " before the shift.
  const unsigned Width = Natural * 8u;
  const auto TestCount = [&] {
    operand(N.B, PrecRelational + 1, Need::Zero);
    Out->append(" < ");
    decimal(Width);
    Out->append(" ? ");
  };
  switch (N.Opcode) {
  case NdOp::INT_ADD: {
    // A pointer to a record that an address moves by a number of bytes is
    // written as itself there: the sum is cast to a pointer to what is
    // read, and a pointer to nothing moves by bytes as the machine's
    // address does. Everywhere else arithmetic reads it as a number.
    const auto Bared = [&](Value X, Value Beside) {
      return pointee(X) == Pointee::Nothing && !pointerText(Beside);
    };
    const Value Bare = !InAddress        ? NoValue
                       : Bared(N.A, N.B) ? N.A
                       : Bared(N.B, N.A) ? N.B
                                         : NoValue;
    // Adding a constant with its top bit set reads as a subtraction.
    if (const std::optional<uint64_t> K = Values.asConstant(N.B);
        K && Values.node(N.B).Aux != ValueGraph::IsAddress && N.Size <= 8 &&
        TempOf[N.B] == 0) {
      const unsigned Shift = 64 - N.Size * 8;
      const int64_t Signed = static_cast<int64_t>(*K << Shift) >> Shift;
      // An address taken away is written as one.
      const bool Address = Values.node(N.B).Aux == ValueGraph::NegatedAddress &&
                           N.Size == Registers.AddressBytes;
      if (Signed < 0 || Address)
        return arithmetic(
            "-", PrecAdditive, N.A, NoValue, Parent, Size, NdOp::INT_SUB,
            uint64_t(0) - static_cast<uint64_t>(Signed), Address, Bare);
    }
    const auto [L, R] = Ordered();
    return arithmetic("+", PrecAdditive, L, R, Parent, Size, N.Opcode, 0,
                      /*Address=*/false, Bare);
  }
  case NdOp::INT_SUB:
    return arithmetic("-", PrecAdditive, N.A, N.B, Parent, Size, N.Opcode);
  case NdOp::INT_MULT: {
    const auto [L, R] = Ordered();
    return arithmetic("*", PrecMultiplicative, L, R, Parent, Size, N.Opcode);
  }
  case NdOp::INT_AND: {
    const auto [L, R] = Ordered();
    return arithmetic("&", PrecBitAnd, L, R, Parent, Size, N.Opcode);
  }
  case NdOp::INT_OR: {
    const auto [L, R] = Ordered();
    return arithmetic("|", PrecBitOr, L, R, Parent, Size, N.Opcode);
  }
  case NdOp::INT_XOR: {
    const auto [L, R] = Ordered();
    return arithmetic("^", PrecBitXor, L, R, Parent, Size, N.Opcode);
  }
  case NdOp::INT_DIV:
  case NdOp::INT_REM:
  case NdOp::INT_SDIV:
  case NdOp::INT_SREM: {
    // Each operand as the number the division takes it for.
    const bool Signed =
        N.Opcode == NdOp::INT_SDIV || N.Opcode == NdOp::INT_SREM;
    const bool Quotient =
        N.Opcode == NdOp::INT_DIV || N.Opcode == NdOp::INT_SDIV;
    const Need Each = Signed ? Need::Signed : Need::Zero;
    const bool Wrapped = Open(PrecMultiplicative);
    const Shown TL = pointerText(N.A) ? numberOperand(N.A, PrecMultiplicative)
                                      : operand(N.A, PrecMultiplicative, Each);
    Out->append(Quotient ? " / " : " % ");
    const Shown TR = pointerText(N.B)
                         ? numberOperand(N.B, PrecMultiplicative + 1)
                         : operand(N.B, PrecMultiplicative + 1, Each);
    Shown T = usual(TL, TR);
    T.Ext = Signed ? Extension::Sign : Extension::Zero;
    return Close(Wrapped, PrecMultiplicative, T);
  }
  case NdOp::INT_LEFT: {
    const uint64_t CountLimit = unsignedBound(Values, N.B);
    const bool Guarded = CountLimit >= Width;
    const unsigned Prec = Guarded ? PrecTernary : PrecShift;
    const bool Wrapped = Open(Prec);
    if (Guarded)
      TestCount();
    const size_t At = Out->size();
    Shown T = numberOperand(N.A, ShiftOperand, Cut ? Size : 0);
    // C shifts in the left operand's type alone. Even a positive int
    // such as 1 cannot be shifted into its sign bit.
    if (T.Bytes < Natural)
      T = cast(At, Out->size(), Size, false, T);
    else if (T.Signed &&
             (T.Ext != Extension::Zero || Guarded ||
              promotedBits(Values, N.A, false) >= T.Bytes * 8u - CountLimit))
      T = cast(At, Out->size(), T.Bytes, false, T);
    Out->append(" << ");
    operand(N.B, ShiftOperand, Need::Zero);
    if (Guarded)
      Out->append(" : 0");
    return Close(Wrapped, Prec, Computed(T));
  }
  case NdOp::INT_RIGHT: {
    const uint64_t CountLimit = unsignedBound(Values, N.B);
    const bool Guarded = CountLimit >= Width;
    const unsigned Prec = Guarded ? PrecTernary : PrecShift;
    const bool Wrapped = Open(Prec);
    if (Guarded)
      TestCount();
    const size_t At = Out->size();
    Shown T = pointerText(N.A) ? numberOperand(N.A, ShiftOperand)
                               : operand(N.A, ShiftOperand, Need::Zero);
    // A narrower type shifts to the same number while the count stays
    // inside it.
    const std::optional<uint64_t> Count = Values.asConstant(N.B);
    if (T.Bytes < Natural && !(Count && *Count < T.Bytes * 8u))
      T = cast(At, Out->size(), N.Size, false, T);
    Out->append(" >> ");
    operand(N.B, ShiftOperand, Need::Zero);
    if (Guarded)
      Out->append(" : 0");
    T.Ext = Extension::Zero;
    return Close(Wrapped, Prec, T);
  }
  case NdOp::INT_ASHR: {
    const bool Wrapped = Open(PrecShift);
    Shown T = pointerText(N.A) ? numberOperand(N.A, ShiftOperand)
                               : operand(N.A, ShiftOperand, Need::SignedWide);
    Out->append(" >> ");
    if (unsignedBound(Values, N.B) < Width) {
      operand(N.B, ShiftOperand, Need::Zero);
    } else {
      // Past the width nothing is left but the sign, as after a shift by
      // one less than the width.
      Out->push_back('(');
      operand(N.B, PrecRelational + 1, Need::Zero);
      Out->append(" < ");
      decimal(Width);
      Out->append(" ? ");
      operand(N.B, PrecTernary + 1, Need::Zero);
      Out->append(" : ");
      decimal(Width - 1);
      Out->push_back(')');
    }
    T.Ext = Extension::Sign;
    return Close(Wrapped, PrecShift, T);
  }
  case NdOp::INT_EQUAL:
  case NdOp::INT_NOTEQUAL:
  case NdOp::INT_LESS:
  case NdOp::INT_LESSEQUAL:
  case NdOp::INT_SLESS:
  case NdOp::INT_SLESSEQUAL:
    return comparison(V, /*Negated=*/false, Parent);
  case NdOp::FLOAT_EQUAL:
  case NdOp::FLOAT_NOTEQUAL:
  case NdOp::FLOAT_LESS:
  case NdOp::FLOAT_LESSEQUAL: {
    // C's comparisons of floating numbers are these: false for a NaN,
    // but != true.
    const bool Equality =
        N.Opcode == NdOp::FLOAT_EQUAL || N.Opcode == NdOp::FLOAT_NOTEQUAL;
    // The graph has the older of two values first, whichever is a number.
    const bool Turned =
        Equality && Values.isConstant(N.A) && !Values.isConstant(N.B);
    const Value Left = Turned ? N.B : N.A, Right = Turned ? N.A : N.B;
    const unsigned SizeL = Values.node(Left).Size;
    const unsigned SizeR = Values.node(Right).Size;
    if (!isFloatFormat(SizeL) || !isFloatFormat(SizeR))
      break;
    const unsigned Prec = Equality ? PrecEquality : PrecRelational;
    const bool Wrapped = Open(Prec);
    floatValue(Left, Prec, SizeL);
    Out->append(N.Opcode == NdOp::FLOAT_EQUAL      ? " == "
                : N.Opcode == NdOp::FLOAT_NOTEQUAL ? " != "
                : N.Opcode == NdOp::FLOAT_LESS     ? " < "
                                                   : " <= ");
    floatValue(Right, Prec + 1, SizeR);
    return Close(Wrapped, Prec, typed(1, Prec));
  }
  case NdOp::FLOAT_ISNAN: {
    const unsigned SizeA = Values.node(N.A).Size;
    if (!isFloatFormat(SizeA))
      break;
    Out->append("__builtin_isnan(");
    floatValue(N.A, PrecLowest, SizeA);
    Out->push_back(')');
    return typed(1, PrecPrimary);
  }
  case NdOp::FLOAT_TRUNC:
  case NdOp::FLOAT_FLOAT2INT:
  case NdOp::FLOAT_FLOAT2UINT: {
    // The integer part. C leaves a value the integer type cannot hold, and
    // a NaN, undefined; the machine gives a result for each: x86 the value
    // it calls indefinite, the least signed integer or the greatest
    // unsigned one, and every other architecture the nearest integer the
    // type holds, and zero for a NaN. The text names which.
    const unsigned SizeA = Values.node(N.A).Size;
    if (!isFloatFormat(SizeA) || N.Size > 8)
      break;
    const bool Signed = N.Opcode != NdOp::FLOAT_FLOAT2UINT;
    Out->append(fpToIntegerPolicy(Image.Arch) == FPToIntegerPolicy::Saturate
                    ? "__saturate_"
                    : "__indefinite_");
    Out->append(Signed ? "int" : "uint");
    decimal(8 * N.Size);
    Out->push_back('(');
    floatValue(N.A, PrecLowest, SizeA);
    Out->push_back(')');
    Shown T = typed(N.Size, PrecPrimary);
    T.Signed = Signed || N.Size <= 2;
    T.Ext = Signed ? Extension::Sign : Extension::Zero;
    return T;
  }
  case NdOp::BOOL_AND:
  case NdOp::BOOL_OR: {
    const unsigned Prec = N.Opcode == NdOp::BOOL_AND ? PrecAnd : PrecOr;
    const bool Wrapped = Open(Prec);
    operand(N.A, Prec, Need::Number);
    Out->append(N.Opcode == NdOp::BOOL_AND ? " && " : " || ");
    operand(N.B, Prec + 1, Need::Number);
    return Close(Wrapped, Prec, typed(1, Prec));
  }
  case NdOp::BOOL_XOR: {
    const bool Wrapped = Open(PrecBitXor);
    operand(N.A, PrecBitXor, Need::Zero);
    Out->append(" ^ ");
    operand(N.B, PrecBitXor + 1, Need::Zero);
    return Close(Wrapped, PrecBitXor, typed(1, PrecBitXor));
  }
  case NdOp::BOOL_NOT: {
    const bool Wrapped = Open(PrecUnary);
    Out->push_back('!');
    operand(N.A, PrecUnary, Need::Number);
    return Close(Wrapped, PrecUnary, typed(1, PrecUnary));
  }
  case NdOp::INT_NOT:
  case NdOp::INT_NEGATE:
  case NdOp::INT_NEG2: {
    const bool Wrapped = Open(PrecUnary);
    Out->push_back(N.Opcode == NdOp::INT_NEG2 ? '-' : '~');
    const size_t At = Out->size();
    Shown T = numberOperand(N.A, PrecUnary, Cut ? Size : 0);
    if (T.Bytes < Natural)
      T = cast(At, Out->size(), Size, false, T);
    return Close(Wrapped, PrecUnary, Computed(T));
  }
  case NdOp::INT_ZEXT:
    // The operand as an unsigned number: C widens that with zeros.
    return operand(N.A, Parent, Need::Zero);
  case NdOp::INT_SEXT:
    // And as a signed one, with its sign.
    return operand(N.A, Parent, Need::Signed);
  case NdOp::SUBBYTES: {
    const uint64_t Offset = Values.constantBits(N.B);
    if (Offset == 0) {
      // The low bytes of a parameter declared as wide as they are: the
      // parameter itself.
      if (const ValueNode &Whole = Values.node(N.A);
          Whole.Kind == ValueKind::Entry && Whole.A < ParameterBytes.size() &&
          ParameterBytes[Whole.A] == N.Size && !padValue(Whole)) {
        entryName(Whole);
        return entryType(Whole, N.Size);
      }
      const size_t At = Out->size();
      const Shown T = value(N.A, Parent, lowWanted(N.Size));
      // A text of this very width already is its own low bytes.
      if (N.Size >= 4 && T.Bytes == N.Size && T.Ext != Extension::Dirty)
        return T;
      return cast(At, Out->size(), N.Size, false, T);
    }
    if (oddBytes(N.Size)) {
      const size_t At = Out->size();
      operand(N.A, ShiftOperand, Need::Wide);
      Out->append(" >> ");
      decimal(Offset * 8);
      Shown T = typed(Values.node(N.A).Size, PrecShift);
      T.Ext = Extension::Dirty;
      return cast(At, Out->size(), N.Size, false, T);
    }
    const bool Wrapped = Open(PrecUnary);
    Out->push_back('(');
    type(N.Size);
    Out->append(")(");
    operand(N.A, ShiftOperand, Need::Wide);
    Out->append(" >> ");
    decimal(Offset * 8);
    Out->push_back(')');
    return Close(Wrapped, PrecUnary, typed(N.Size, PrecUnary));
  }
  case NdOp::SELECT: {
    const bool Wrapped = Open(PrecTernary);
    operand(N.A, PrecTernary + 1, Need::Number);
    Out->append(" ? ");
    const size_t AtB = Out->size();
    Shown TB = integerAssignment(N.B, PrecTernary + 1);
    const size_t EndB = Out->size();
    Out->append(" : ");
    const Shown TC = integerAssignment(N.C, PrecTernary);
    Shown T = usual(TB, TC);
    if (TB.Ext == Extension::Dirty || TC.Ext == Extension::Dirty) {
      T.Ext = Extension::Dirty;
    } else if (TB.Ext == TC.Ext) {
      T.Ext = TB.Ext;
    } else if (T.Bytes == N.Size) {
      // C brings both to the value's own width, each as what it is.
      T.Ext = T.Signed ? Extension::Sign : Extension::Zero;
    } else if (N.Size == 8 || N.Size == 16) {
      // One read as unsigned and one as signed, in a narrower type: the
      // first takes the value's type and C widens the other to it.
      TB = cast(AtB, EndB, N.Size, false, TB);
      T = usual(TB, TC);
      T.Ext = Extension::Zero;
    } else {
      T.Ext = Extension::Dirty;
    }
    return Close(Wrapped, PrecTernary, T);
  }
  case NdOp::CONCAT: {
    const unsigned LowBytes = Values.node(N.B).Size;
    if (N.Size > 16)
      break;
    // The high part moved up past the low one, in a type that holds both.
    // Nothing is below it where the low one is zero.
    const bool Alone = N.Size == 16 && Values.isWideZero(N.B);
    const unsigned Prec = Alone ? PrecShift : PrecBitOr;
    const bool Wrapped = Open(Prec);
    const size_t At = Out->size();
    Shown TH = pointerText(N.A) ? numberOperand(N.A, ShiftOperand)
                                : operand(N.A, ShiftOperand, Need::Zero);
    if (TH.Bytes < Natural || (TH.Signed && N.Size * 8 > 31))
      TH = cast(At, Out->size(), Natural, false, TH);
    Out->append(" << ");
    decimal(LowBytes * 8);
    if (Alone)
      return Close(Wrapped, Prec, TH);
    Out->append(" | ");
    const Shown TL = pointerText(N.B) ? numberOperand(N.B, PrecBitOr + 1)
                                      : operand(N.B, PrecBitOr + 1, Need::Zero);
    Shown T = usual(TH, TL);
    return Close(Wrapped, Prec, T);
  }
  default:
    break;
  }
  if (const Value One = Values.repeatedIn(V); One != NoValue) {
    const unsigned Format = One < FloatOf.size() ? FloatOf[One] : 0;
    Out->append(
        Registers.NameRepeated(Values.node(One).Size, Format != 0, N.Size));
    Out->push_back('(');
    if (Format)
      floatValue(One, PrecLowest, Format);
    else
      operand(One, PrecLowest, Need::Zero);
    Out->push_back(')');
    return typed(N.Size, PrecPrimary);
  }
  // Everything else is spelled as its operation applied to its operands:
  // by the architecture's name for it, or by LowIR's, with the width of the
  // result where that alone leaves it open.
  // The mask of the elements' highest bits is an int to C. That of a
  // comparison has a type as wide as it is.
  const uint8_t Code = Values.elementsOf(V);
  const bool Mask =
      Code && elementOperation(Code).Does == ElementOperation::Gathered;
  if (Mask) {
    Out->push_back('(');
    typeName(*Out, N.Size, /*Signed=*/false);
    Out->push_back(')');
  }
  if (Values.isNamedOperation(V)) {
    Out->append(Registers.NameOf(
        N.Aux, std::max<unsigned>(N.Size, Values.node(N.A).Size)));
  } else {
    Out->append("__");
    Out->append(llvm::StringRef(ndOpName(N.Opcode)).lower());
    decimal(N.Size * 8);
  }
  Out->push_back('(');
  // The suffix names the flag's result width. A literal such as 1
  // otherwise makes both byte and word additions look like int additions.
  const bool Flag = N.Opcode == NdOp::INT_CARRY || N.Opcode == NdOp::INT_SOVF ||
                    N.Opcode == NdOp::INT_SBOR;
  operand(N.A, PrecLowest, Flag ? Need::FlagWidth : Need::Zero);
  if (N.B != NoValue) {
    Out->append(", ");
    operand(N.B, PrecLowest, Need::Zero);
  }
  if (N.C != NoValue) {
    Out->append(", ");
    operand(N.C, PrecLowest, Need::Zero);
  }
  Out->push_back(')');
  return typed(N.Size, Mask ? PrecUnary : PrecPrimary);
}

FunctionPrinter::SignIdiom
FunctionPrinter::signIdiomOf(Value V, Value &X, Value &Y,
                             llvm::SmallVectorImpl<Value> *Parts) const {
  const ValueNode &N = Values.node(V);
  const unsigned Bytes = N.Size;
  const uint64_t Sign = uint64_t(1) << (Bytes * 8 - 1);
  const uint64_t Magnitude = Sign - 1;
  // V is Of under a mask of Mask: the operation with that constant, or
  // with memory the image never changes that holds it.
  const auto Masked = [&](Value Of, NdOp Opcode, uint64_t Mask, Value &Kept) {
    const ValueNode &M = Values.node(Of);
    if (M.Kind != ValueKind::Operation || M.Opcode != Opcode ||
        M.Size != Bytes || M.B == NoValue)
      return false;
    for (const auto &[Operand, Other] :
         {std::pair(M.B, M.A), std::pair(M.A, M.B)}) {
      std::optional<uint64_t> Constant = Values.asConstant(Operand);
      if (!Constant)
        Constant = fixedBits(Operand);
      if (Constant && *Constant == Mask && Values.node(Other).Size == Bytes) {
        Kept = Other;
        return true;
      }
    }
    return false;
  };
  if (Masked(V, NdOp::INT_AND, Magnitude, X))
    return AbsoluteIdiom;
  if (Masked(V, NdOp::INT_XOR, Sign, X))
    return NegatedIdiom;
  if (N.Opcode != NdOp::INT_OR || N.B == NoValue)
    return NoSignIdiom;
  for (const auto &[Low, High] : {std::pair(N.A, N.B), std::pair(N.B, N.A)}) {
    Value Signs = NoValue;
    if (!Masked(Low, NdOp::INT_AND, Magnitude, X) ||
        !Masked(High, NdOp::INT_AND, Sign, Signs))
      continue;
    if (Parts) {
      Parts->push_back(Low);
      Parts->push_back(High);
    }
    const ValueNode &S = Values.node(Signs);
    if (S.Kind == ValueKind::Operation && S.Opcode == NdOp::INT_NOT &&
        S.Size == Bytes) {
      if (Parts)
        Parts->push_back(Signs);
      Y = S.A;
      return CopyNegatedSignIdiom;
    }
    Y = Signs;
    return CopySignIdiom;
  }
  return NoSignIdiom;
}

unsigned FunctionPrinter::laneFormat(Value V) const {
  for (Value Lane = Values.lanesOf(V);;) {
    const ValueNode &N = Values.node(Lane);
    if (N.Kind != ValueKind::Operation)
      return 0;
    if (readsFloat(N.Opcode))
      return Values.node(N.A).Size;
    if (N.Opcode == NdOp::CONCAT)
      Lane = N.B;
    else if (N.Opcode == NdOp::INT_ZEXT || N.Opcode == NdOp::SELECT ||
             Values.repeatedIn(Lane) != NoValue)
      Lane = N.A;
    else
      return 0;
  }
}

void FunctionPrinter::floatTypes() {
  const size_t Nodes = Values.size();
  // Nothing is floating in a function without a floating operation: the
  // tables stay empty, and every look into them asks for their size.
  FloatOf.clear();
  CellFloat.clear();
  CellNamed.clear();
  Parameters.clear();
  // A function whose walk lifted no floating operation, and none of whose
  // intrinsics was read as plain operations, has none, unless it returns
  // a value of a register stack that holds floating values only, or passes
  // one that a format names.
  bool Any = Flow->returnsOnStack() || Body->FormatsFloats;
  if (!Function->Floating && !Body->ReadIntrinsics && !Any)
    return;
  const ValueNode *const Node = Values.nodes().data();
  for (Value V = 1; V < Nodes && !Any; ++V) {
    // A value of ten bytes, x87's, is a long double however it is moved.
    Value X = NoValue, Y = NoValue;
    Any = Node[V].Size == 10 ||
          (Node[V].Kind == ValueKind::Operation &&
           (producesFloat(Node[V].Opcode) || readsFloat(Node[V].Opcode) ||
            signIdiom(V, X, Y) != NoSignIdiom));
  }
  if (!Any)
    return;
  FloatOf.assign(Nodes, 0);
  CellFloat.assign(Registers.CellCount, 0);
  CellNamed.assign(Registers.CellCount, 0);
  Parameters.assign(Registers.CellCount, 0);
  // The values the text can show: those the statements and the cells
  // blocks leave for later ones are made of. A value made and never used,
  // as a register's whole width written with one of its parts, reads
  // nothing.
  FloatLive.assign(Nodes, 0);
  const auto Root = [&](Value X) {
    if (X != NoValue && X < Nodes)
      FloatLive[X] = 1;
  };
  for (const Statement &S : Body->Statements) {
    Root(S.A);
    Root(S.B);
    for (Value X : Body->operands(S))
      Root(X);
  }
  for (uint32_t Id : Graph->Order)
    for (const CellValue &Left : Body->outs(Body->Blocks[Id]))
      if (Flow->liveOut(Id, Left.Cell))
        Root(Left.V);
  // The sign bit of a value of a floating operation, as integer operations
  // clear it, flip it or give it another's: the floating value C's function
  // or operator makes. The operations the change is made of are not read
  // for it.
  FloatIdiom.assign(Nodes, 0);
  FloatAbsorbed.assign(Nodes, 0);
  {
    llvm::SmallVector<Value, 4> Parts;
    // A value of a floating operation, or what a register that carries
    // floating arguments or results holds where the function starts.
    const auto Floating = [&](Value X) {
      const ValueNode &M = Values.node(X);
      if (M.Kind == ValueKind::Operation)
        return producesFloat(M.Opcode);
      return M.Kind == ValueKind::Entry &&
             (M.A == Registers.FloatResult ||
              llvm::is_contained(Registers.FloatArguments, M.A));
    };
    // Operands predate the node that uses them. Propagate liveness
    // during the reverse scan, even through absorbed sign operations.
    for (Value V = static_cast<Value>(Nodes); V-- > 1;) {
      if (!FloatLive[V])
        continue;
      const ValueNode &N = Values.node(V);
      if (N.Kind == ValueKind::Operation) {
        Root(N.A);
        Root(N.B);
        Root(N.C);
      } else if (N.Kind == ValueKind::Load) {
        Root(N.A);
      } else if (N.Kind == ValueKind::Piece) {
        Root(N.A);
        Root(N.B);
      }
      if (FloatAbsorbed[V] || N.Kind != ValueKind::Operation)
        continue;
      Value X = NoValue, Y = NoValue;
      Parts.clear();
      const SignIdiom Kind = signIdiom(V, X, Y, &Parts);
      if (Kind == NoSignIdiom ||
          !(Floating(X) || (Y != NoValue && Floating(Y))))
        continue;
      FloatIdiom[V] = Kind;
      for (Value Part : Parts)
        FloatAbsorbed[Part] = 1;
    }
  }
  // What each value is read as: the floating format an operation reads it
  // in, and whether anything reads it as an integer.
  FloatWant.assign(Nodes, 0);
  IntegerUse.assign(Nodes, 0);
  const auto AsInteger = [&](Value X) {
    if (X != NoValue)
      IntegerUse[X] = 1;
  };
  const auto AsFloat = [&](Value X) {
    if (X == NoValue)
      return;
    const unsigned Bytes = Values.node(X).Size;
    if (isFloatFormat(Bytes))
      FloatWant[X] = static_cast<uint8_t>(Bytes);
    else
      IntegerUse[X] = 1;
  };
  for (Value V = 1; V < Nodes; ++V) {
    const ValueNode &N = Values.node(V);
    if (!FloatLive[V] || FloatAbsorbed[V])
      continue;
    if (FloatIdiom[V]) {
      Value X = NoValue, Y = NoValue;
      signIdiom(V, X, Y);
      FloatOf[V] = static_cast<uint8_t>(N.Size);
      AsFloat(X);
      AsFloat(Y);
      continue;
    }
    switch (N.Kind) {
    case ValueKind::Load:
      AsInteger(N.A);
      break;
    case ValueKind::Piece:
      AsInteger(N.A);
      AsInteger(N.B);
      break;
    case ValueKind::Operation: {
      // A choice reads its condition; its two values are what it is.
      if (N.Opcode == NdOp::SELECT) {
        AsInteger(N.A);
        break;
      }
      // One number all over a vector is what the operations on the vector
      // read it as.
      if (Values.repeatedIn(V) != NoValue)
        break;
      if (Values.hasLanes(V))
        if (const unsigned Format = laneFormat(V))
          for (Value X : {N.A, N.B, N.C})
            if (const Value One = X == NoValue ? NoValue : Values.repeatedIn(X);
                One != NoValue && Values.node(One).Size == Format)
              AsFloat(One);
      if (producesFloat(N.Opcode) && isFloatFormat(N.Size))
        FloatOf[V] = static_cast<uint8_t>(N.Size);
      const bool Floating = readsFloat(N.Opcode);
      for (Value X : {N.A, N.B, N.C}) {
        if (Floating)
          AsFloat(X);
        else
          AsInteger(X);
      }
      break;
    }
    default:
      break;
    }
  }
  // A transfer reads the integer argument and result cells as integers,
  // and what it passes in the floating ones as it is; a store writes its
  // value in that value's own type.
  const size_t Integers = Registers.IntegerArguments.size();
  const size_t Floats = Registers.FloatArguments.size();
  for (const Statement &S : Body->Statements) {
    AsInteger(S.A);
    const llvm::ArrayRef<Value> Operands = Body->operands(S);
    switch (S.Kind) {
    case StatementKind::Store:
      break;
    case StatementKind::Call:
    case StatementKind::TailCall:
    case StatementKind::RunsInto:
    case StatementKind::ComputedJump:
      for (size_t K = 0; K < Operands.size(); ++K)
        if (K < Integers || K >= Integers + Floats)
          AsInteger(Operands[K]);
        // A floating argument a format names is a double.
        else if (K - Integers < S.FormatFloats)
          AsFloat(Operands[K]);
      break;
    case StatementKind::Return:
      for (size_t K = 0; K < Operands.size(); ++K)
        if (K != 2)
          AsInteger(Operands[K]);
      break;
    default:
      for (Value X : Operands)
        AsInteger(X);
      break;
    }
  }
  // What is known of each value: nothing yet (zero), that it is an
  // integer (one), or the bytes of the floating format it is. What only
  // holds bits is floating where only floating operations read it; a
  // constant reads as either.
  std::vector<uint8_t> &State = FloatState;
  State.assign(Nodes, 0);
  // A choice between two values holds bits as they do.
  const auto IsChoice = [](const ValueNode &N) {
    return N.Kind == ValueKind::Operation && N.Opcode == NdOp::SELECT &&
           isFloatFormat(N.Size);
  };
  const auto HoldsBits = [&](const ValueNode &N) {
    return N.Kind == ValueKind::Entry || N.Kind == ValueKind::Load ||
           N.Kind == ValueKind::Result || N.Kind == ValueKind::Clobbered ||
           IsChoice(N);
  };
  const auto CarriesFloatResult = [&](const ValueNode &N) {
    return N.Kind == ValueKind::Result && N.B == ValueGraph::FloatResult &&
           N.A < Body->Statements.size() &&
           Body->Statements[N.A].Kind == StatementKind::Call &&
           Registers.FloatResult != UINT32_MAX;
  };
  FloatMembers.clear();
  for (Value V = 1; V < Nodes; ++V) {
    if (!FloatLive[V])
      continue;
    const ValueNode &N = Values.node(V);
    if (N.Kind == ValueKind::Constant)
      continue;
    if (N.Kind == ValueKind::Entry && N.A < CellFloat.size())
      FloatMembers.emplace_back(N.A, V);
    else if (CarriesFloatResult(N))
      FloatMembers.emplace_back(Registers.FloatResult, V);
    if (FloatOf[V])
      State[V] = FloatOf[V];
    // x87's extended format is the only value of ten bytes there is.
    else if (N.Size == 10 && HoldsBits(N))
      State[V] = 10;
    else if (!HoldsBits(N) || IntegerUse[V])
      State[V] = 1;
    else
      State[V] = FloatWant[V];
  }
  // The groups of values the text writes as one type: a cell, of every
  // value read from it and every value a block leaves in it for a later
  // one, a call's floating result being a value of the cell that carries
  // it; and a choice, of what it is and the two values it chooses from.
  // A group is the type most of its values known to be of one are, where
  // more are of it than of any other: what reads or writes it as another
  // type sees its bits, so the type that needs the fewest such casts reads
  // best. A value that holds bits and nothing else is known of takes the
  // type of a group of it that has one.
  for (uint32_t Id : Graph->Order)
    for (const CellValue &Left : Body->outs(Body->Blocks[Id]))
      if (Left.Cell < CellFloat.size() && Flow->liveOut(Id, Left.Cell))
        FloatMembers.emplace_back(Left.Cell, Left.V);
  // Only a live choice needs a group beyond the register cells. Number
  // those choices consecutively in value order.
  const uint32_t Cells = static_cast<uint32_t>(CellFloat.size());
  uint32_t VoteGroups = Cells;
  for (Value V = 1; V < Nodes; ++V) {
    const ValueNode &N = Values.node(V);
    if (FloatLive[V] && IsChoice(N)) {
      FloatMembers.emplace_back(VoteGroups, V);
      FloatMembers.emplace_back(VoteGroups, N.B);
      FloatMembers.emplace_back(VoteGroups, N.C);
      ++VoteGroups;
    }
  }
  // Votes by group: integers, then each floating format.
  constexpr unsigned Kinds = 4;
  const auto KindOf = [](uint8_t Known) -> unsigned {
    return Known == 4 ? 1 : Known == 8 ? 2 : Known == 10 ? 3 : 0;
  };
  static constexpr uint8_t KnownOf[Kinds] = {1, 4, 8, 10};
  std::vector<uint8_t> &Cell = CellState;
  for (unsigned Round = 0; Round <= Nodes; ++Round) {
    FloatVotes.assign(static_cast<size_t>(VoteGroups) * Kinds, 0);
    for (const auto &[In, V] : FloatMembers)
      if (State[V])
        ++FloatVotes[static_cast<size_t>(In) * Kinds + KindOf(State[V])];
    Cell.assign(VoteGroups, 0);
    for (const auto &[In, V] : FloatMembers) {
      const uint32_t *Votes = &FloatVotes[static_cast<size_t>(In) * Kinds];
      unsigned Best = 0;
      bool Tied = false;
      for (unsigned K = 1; K < Kinds; ++K)
        if (Votes[K] > Votes[Best]) {
          Best = K;
          Tied = false;
        } else if (Votes[K] == Votes[Best]) {
          Tied = true;
        }
      Cell[In] = Votes[Best] && !Tied ? KnownOf[Best] : 0;
    }
    bool Changed = false;
    for (const auto &[In, V] : FloatMembers)
      if (!State[V] && Cell[In] && HoldsBits(Values.node(V))) {
        State[V] = Cell[In];
        Changed = true;
      }
    if (!Changed)
      break;
  }
  for (size_t In = 0; In < CellFloat.size(); ++In)
    CellFloat[In] = isFloatFormat(Cell[In]) ? Cell[In] : 0;
  // A value that holds bits is floating where that is all that is known
  // of it, and the value of a cell is written as the cell is: the text
  // names it by the cell. A call's floating result is written as a call
  // of its own, and is what is known of it.
  uint32_t NextChoiceGroup = Cells;
  for (Value V = 1; V < Nodes; ++V) {
    const ValueNode &N = Values.node(V);
    if (!HoldsBits(N))
      continue;
    FloatOf[V] = isFloatFormat(State[V]) && State[V] == N.Size ? State[V] : 0;
    if (FloatLive[V] && IsChoice(N)) {
      const uint8_t Format = Cell[NextChoiceGroup++];
      FloatOf[V] = isFloatFormat(Format) && Format == N.Size ? Format : 0;
    }
    if (N.Kind == ValueKind::Entry && N.A < CellFloat.size())
      FloatOf[V] = CellFloat[N.A] == N.Size ? CellFloat[N.A] : 0;
  }
}

std::optional<std::string> FunctionPrinter::wholeLiteral(Value V,
                                                         unsigned Bytes) {
  const ValueNode &N = Values.node(V);
  std::optional<uint64_t> Bits;
  if (N.Kind == ValueKind::Constant && N.Aux != ValueGraph::IsAddress)
    Bits = Values.constantBits(V);
  else if (N.Kind == ValueKind::Load)
    Bits = fixedBits(V);
  if (!Bits || (N.Size != 4 && N.Size != 8))
    return std::nullopt;
  double Number = 0;
  if (N.Size == 4) {
    const uint32_t Narrow = static_cast<uint32_t>(*Bits);
    float Single = 0;
    std::memcpy(&Single, &Narrow, sizeof Single);
    Number = Single;
  } else {
    std::memcpy(&Number, &*Bits, sizeof Number);
  }
  // Every whole number below 2^53 has a decimal of at most sixteen digits
  // that is exactly it.
  if (!std::isfinite(Number) || Number != std::trunc(Number) ||
      std::fabs(Number) >= 0x1p53)
    return std::nullopt;
  char Text[32] = {};
  std::snprintf(Text, sizeof Text, "%.17g", Number);
  std::string Spelled(Text);
  Spelled.append(".0");
  Spelled.append(Bytes == 4 ? "f" : Bytes == 8 ? "" : "L");
  return Spelled;
}

FunctionPrinter::Shown
FunctionPrinter::floatLiteral(uint64_t Bits, unsigned Bytes, unsigned Parent) {
  Shown T;
  if (Bytes == 4 || Bytes == 8) {
    double Number = 0;
    if (Bytes == 4) {
      const uint32_t Narrow = static_cast<uint32_t>(Bits);
      float Single = 0;
      std::memcpy(&Single, &Narrow, sizeof Single);
      Number = Single;
    } else {
      std::memcpy(&Number, &Bits, sizeof Number);
    }
    if (std::isfinite(Number)) {
      // The shortest decimal that reads back as these very bits.
      char Text[64] = {};
      for (int Digits = 1; Digits <= 17; ++Digits) {
        std::snprintf(Text, sizeof Text, "%.*g", Digits, Number);
        uint64_t Back = 0;
        if (Bytes == 4) {
          const float Read = std::strtof(Text, nullptr);
          uint32_t Narrow = 0;
          std::memcpy(&Narrow, &Read, sizeof Narrow);
          Back = Narrow;
        } else {
          const double Read = std::strtod(Text, nullptr);
          std::memcpy(&Back, &Read, sizeof Back);
        }
        if (Back == (Bytes == 4 ? (Bits & 0xffffffffu) : Bits))
          break;
      }
      std::string Spelled(Text);
      if (Spelled.find_first_of(".e") == std::string::npos)
        Spelled.append(".0");
      if (Bytes == 4)
        Spelled.push_back('f');
      // A negative number is a minus applied to it.
      const bool Negative = Spelled[0] == '-';
      const bool Wrapped = Negative && PrecUnary < Parent;
      if (Wrapped)
        Out->push_back('(');
      Out->append(Spelled);
      if (Wrapped)
        Out->push_back(')');
      T.Prec = Negative && !Wrapped ? PrecUnary : PrecPrimary;
      return T;
    }
  }
  // An infinity, and the NaN C's library makes, are its functions of them,
  // negated where the sign is set; a NaN of another payload, or a format no
  // literal spells, is the bits.
  if (Bytes == 4 || Bytes == 8) {
    const uint64_t Sign = uint64_t(1) << (Bytes * 8 - 1);
    const uint64_t Magnitude = (Bytes == 4 ? Bits & 0xffffffffu : Bits) & ~Sign;
    const uint64_t Infinity = Bytes == 4 ? 0x7f800000u : 0x7ff0000000000000u;
    const uint64_t QuietNaN = Bytes == 4 ? 0x7fc00000u : 0x7ff8000000000000u;
    if (Magnitude == Infinity || Magnitude == QuietNaN) {
      const bool Negative = (Bits & Sign) != 0;
      const bool Wrapped = Negative && PrecUnary < Parent;
      if (Wrapped)
        Out->push_back('(');
      if (Negative)
        Out->push_back('-');
      Out->append(Magnitude == Infinity ? "__builtin_inf" : "__builtin_nan");
      Out->append(floatSuffix(Bytes));
      Out->append(Magnitude == Infinity ? "()" : "(\"\")");
      if (Wrapped)
        Out->push_back(')');
      T.Prec = Negative && !Wrapped ? PrecUnary : PrecPrimary;
      return T;
    }
  }
  Out->append("__builtin_bit_cast(");
  Out->append(floatTypeName(Bytes));
  Out->append(", ");
  if (Bytes == 4)
    Out->append("(uint32_t)");
  else
    Out->append("(uint64_t)");
  literal(Bits);
  Out->push_back(')');
  T.Prec = PrecPrimary;
  return T;
}

FunctionPrinter::Shown FunctionPrinter::floatValue(Value V, unsigned Parent,
                                                   unsigned Bytes) {
  const ValueNode &N = Values.node(V);
  Shown T;
  T.Prec = PrecPrimary;
  // Bits of a value of another type, read as this one: as many as it has,
  // the value's own made as wide or as narrow first.
  const auto Reinterpret = [&]() {
    Out->append("__builtin_bit_cast(");
    Out->append(floatTypeName(Bytes));
    Out->append(", ");
    if (N.Size != Bytes) {
      Out->push_back('(');
      type(Bytes);
      Out->push_back(')');
      value(V, PrecUnary);
    } else {
      value(V, PrecLowest);
    }
    Out->push_back(')');
    return T;
  };
  if (V < FloatOf.size() && FloatOf[V] == Bytes) {
    if (const uint32_t Name = TempOf[V]) {
      if (BitTemps.count(Name)) {
        Out->append("__builtin_bit_cast(");
        Out->append(floatTypeName(Bytes));
        Out->append(", ");
        temp(Name);
        Out->push_back(')');
        return T;
      }
      temp(Name);
      return T;
    }
    if (UseAssigned)
      if (const auto Register = Assigned.find(V); Register != Assigned.end()) {
        const uint32_t Cell = Register->second - 1;
        if (CellFloat[Cell] == Bytes) {
          cellName(Cell);
          return T;
        }
        Out->append("__builtin_bit_cast(");
        Out->append(floatTypeName(Bytes));
        Out->append(", ");
        cellName(Cell);
        Out->push_back(')');
        return T;
      }
    switch (N.Kind) {
    case ValueKind::Operation:
      return floatBody(V, Parent);
    case ValueKind::Entry:
      entryName(N);
      return T;
    case ValueKind::Result:
      // A call's integer result reads as the callee's integer type, as one
      // an integer register brings back under a convention without
      // floating registers does: a float read of it reads its bits.
      if (N.B != ValueGraph::FloatResult) {
        Out->append("__builtin_bit_cast(");
        Out->append(floatTypeName(Bytes));
        Out->append(", ");
        body(V, PrecLowest);
        Out->push_back(')');
        return T;
      }
      T.Prec = body(V, Parent).Prec;
      return T;
    case ValueKind::Load: {
      // A number the image keeps in memory it never changes.
      if ((Bytes == 4 || Bytes == 8) && N.Size == Bytes)
        if (const std::optional<uint64_t> Bits = fixedBits(V))
          return floatLiteral(*Bits, Bytes, Parent);
      const bool Wrapped = PrecUnary < Parent;
      if (Wrapped)
        Out->push_back('(');
      memory(N.A, N.Size, N.Aux, Bytes);
      if (Wrapped)
        Out->push_back(')');
      T.Prec = Wrapped ? PrecPrimary : PrecUnary;
      return T;
    }
    default:
      T.Prec = body(V, Parent).Prec;
      return T;
    }
  }
  // Not a floating value of this format.
  if (N.Kind == ValueKind::Constant && N.Aux != ValueGraph::IsAddress &&
      N.Size == Bytes && Bytes <= 8)
    return floatLiteral(Values.constantBits(V), Bytes, Parent);
  // Memory read as this format holds the same bits: a number, where the
  // image never changes it.
  if (N.Kind == ValueKind::Load && N.Size == Bytes && TempOf[V] == 0 &&
      !(UseAssigned && Assigned.count(V))) {
    if (Bytes == 4 || Bytes == 8)
      if (const std::optional<uint64_t> Bits = fixedBits(V))
        return floatLiteral(*Bits, Bytes, Parent);
    const bool Wrapped = PrecUnary < Parent;
    if (Wrapped)
      Out->push_back('(');
    memory(N.A, N.Size, N.Aux, Bytes);
    if (Wrapped)
      Out->push_back(')');
    T.Prec = Wrapped ? PrecPrimary : PrecUnary;
    return T;
  }
  return Reinterpret();
}

std::optional<uint64_t> FunctionPrinter::fixedBits(Value V) const {
  const ValueNode *N = &Values.node(V);
  const unsigned Bytes = N->Size;
  uint64_t Offset = 0;
  if (N->Kind == ValueKind::Operation && N->Opcode == NdOp::SUBBYTES) {
    const std::optional<uint64_t> Within = Values.asConstant(N->B);
    if (!Within)
      return std::nullopt;
    Offset = *Within;
    N = &Values.node(N->A);
  }
  if (N->Kind != ValueKind::Load || N->Aux != 0 || Bytes > 8)
    return std::nullopt;
  const std::optional<uint64_t> At = Values.asConstant(N->A);
  if (!At)
    return std::nullopt;
  return unrelocatedBytes(Image, Names.RelocatedAt, *At + Offset, Bytes);
}

Value FunctionPrinter::lowPart(Value V, unsigned Bytes) const {
  while (TempOf[V] == 0) {
    const ValueNode &N = Values.node(V);
    Value Old = NoValue, New = NoValue;
    if (N.Kind == ValueKind::Operation &&
        (N.Opcode == NdOp::INT_ZEXT || N.Opcode == NdOp::INT_SEXT))
      New = N.A;
    else if (N.Kind == ValueKind::Operation && N.Opcode == NdOp::CONCAT)
      New = N.B;
    else if (const Value One = Values.repeatedIn(V); One != NoValue)
      New = One;
    else if (!Values.lowBytesWritten(V, Old, New))
      break;
    if (Values.node(New).Size < Bytes)
      break;
    V = New;
  }
  return V;
}

bool FunctionPrinter::keepsDouble(Value V) const {
  const ValueNode &Part = Values.node(V);
  if (FloatOf.empty() || Part.Kind != ValueKind::Operation ||
      Part.Opcode != NdOp::SUBBYTES || Values.asConstant(Part.B) != 0u)
    return false;
  const ValueNode &Kept = Values.node(Part.A);
  if (Kept.Kind != ValueKind::Entry || !Registers.holdsVector(Kept.A))
    return false;
  bool Some = false;
  for (uint32_t Id : Graph->Order)
    for (const CellValue &Left : Body->outs(Body->Blocks[Id])) {
      if (Left.Cell != Kept.A)
        continue;
      Value Low = Left.V;
      for (Value Within = Low; Within != NoValue;) {
        Low = Values.hasLanes(Within) ? Values.lanesOf(Within) : Within;
        const ValueNode &N = Values.node(Low);
        Within = NoValue;
        if (N.Kind == ValueKind::Operation)
          Within =
              N.Opcode == NdOp::CONCAT ? N.B
              : N.Opcode == NdOp::INT_ZEXT || (N.Opcode == NdOp::SUBBYTES &&
                                               Values.asConstant(N.B) == 0u)
                  ? N.A
                  : Values.repeatedIn(Low);
      }
      const ValueNode &N = Values.node(Low);
      if (N.Kind != ValueKind::Operation)
        continue;
      // Numbers of another kind are left there too, or none that are read so.
      if (!producesFloat(N.Opcode) || N.Size != Part.Size)
        return false;
      Some = true;
    }
  return Some;
}

unsigned FunctionPrinter::formatReturned(Value V) const {
  const ValueNode &N = Values.node(V);
  if (V < FloatOf.size() && FloatOf[V])
    return FloatOf[V];
  return keepsDouble(V) ? N.Size : 0;
}

void FunctionPrinter::findReturnFormat() {
  ReturnFormat = 0;
  // What is stated of the result outranks what its bits show.
  if (Stated && Stated->Returns == StatedFunction::Result::Floating) {
    ReturnFormat = Stated->ResultBytes;
    return;
  }
  const uint32_t Result = Registers.FloatResult;
  if (Result == UINT32_MAX || Flow->returnsOnStack())
    return;
  // Of the numbers it returns, and of the words that are only read from memory
  // or given, the one format there is; and whether any other bits are.
  constexpr unsigned Unlike = UINT_MAX;
  unsigned Numbers = 0, Words = 0;
  bool Bits = false, Kept = false;
  const auto Add = [](unsigned &To, unsigned Of) {
    To = To == 0 || To == Of ? Of : Unlike;
  };
  const auto See = [&](Value V) {
    const ValueNode &N = Values.node(V);
    if (const unsigned Of = formatReturned(V)) {
      Add(Numbers, Of);
    } else if (N.Kind == ValueKind::Load && (N.Size == 4 || N.Size == 8)) {
      Add(Words, N.Size);
    } else if (N.Kind == ValueKind::Constant &&
               N.Aux != ValueGraph::IsAddress && (N.Size == 4 || N.Size == 8)) {
      // Zero is a number of either format, and one of eight bytes that a float
      // of four widened with zeros is says nothing.
      const uint64_t Of = Values.constantBits(V);
      if (N.Size == 4 || Of >> 32)
        Add(Words, N.Size);
      else
        Bits |= Of != 0;
    } else if (N.Kind == ValueKind::Operation || N.Kind == ValueKind::Piece) {
      Bits = true;
    } else {
      Kept |= N.Kind == ValueKind::Entry && N.A == Result;
    }
  };
  for (uint32_t Id : Graph->Order) {
    const llvm::ArrayRef<Statement> Statements =
        Body->statements(Body->Blocks[Id]);
    if (Statements.empty() || Statements.back().Kind != StatementKind::Return)
      continue;
    if (Flow->returnsInteger(Statements.back()))
      return;
    if (Flow->returnsFloat(Statements.back()))
      See(Body->operands(Statements.back())[2]);
  }
  // What the blocks before leave in the register for it.
  for (uint32_t Id : Graph->Order) {
    if (!Kept)
      break;
    const BlockBody &B = Body->Blocks[Id];
    if (!Flow->liveOut(Id, Result))
      continue;
    for (const CellValue &Left : Body->outs(B))
      if (Left.Cell == Result)
        See(Left.V);
    if (B.ResultOf[2] != NoStatement && Result < CellFloat.size() &&
        CellFloat[Result])
      Add(Numbers, CellFloat[Result]);
  }
  const unsigned Format = Numbers ? Numbers : Bits ? 0 : Words;
  ReturnFormat = isFloatFormat(Format) ? Format : 0;
}

void FunctionPrinter::floatResult(Value V) {
  const ValueNode &N = Values.node(V);
  unsigned Bytes = ReturnFormat;
  // A register stack holds numbers, whatever the format each was made in.
  if (!Bytes && Flow->returnsOnStack())
    Bytes = V < FloatOf.size() ? FloatOf[V] : 0;
  if (!Bytes) {
    returned(value(V, PrecLowest).Bytes);
    return;
  }
  returned(Bytes, /*Float=*/true);
  floatValue(keepsDouble(V) ? N.A : lowPart(V, Bytes), PrecLowest, Bytes);
}

void FunctionPrinter::resultLeft(const Assignment &A) {
  // The type its name was declared with, bits as wide as the register or a
  // number, may be another than the one the function returns.
  const unsigned Named = A.Cell < CellFloat.size() && !BitTemps.count(A.Temp)
                             ? CellFloat[A.Cell]
                             : 0;
  const unsigned Holds = Named ? Named : Registers.cellBytes(A.Cell);
  const unsigned Bytes = ReturnFormat ? ReturnFormat : Holds;
  returned(Bytes, /*Float=*/ReturnFormat != 0);
  if (Named == ReturnFormat) {
    temp(A.Temp);
    return;
  }
  if (ReturnFormat) {
    Out->append("__builtin_bit_cast(");
    Out->append(floatTypeName(ReturnFormat));
    Out->append(", ");
    if (Bytes < Holds) {
      Out->push_back('(');
      type(Bytes);
      Out->push_back(')');
    }
  }
  if (Named) {
    Out->append("__builtin_bit_cast(");
    type(Named);
    Out->append(", ");
  }
  temp(A.Temp);
  if (Named)
    Out->push_back(')');
  if (ReturnFormat)
    Out->push_back(')');
}

FunctionPrinter::Shown FunctionPrinter::floatBody(Value V, unsigned Parent) {
  const ValueNode &N = Values.node(V);
  const unsigned Bytes = N.Size;
  Shown T;
  const auto Operand = [&](Value X, unsigned Prec) {
    return floatValue(X, Prec, Values.node(X).Size);
  };
  if (V < FloatIdiom.size() && FloatIdiom[V]) {
    Value X = NoValue, Y = NoValue;
    const SignIdiom Kind = signIdiom(V, X, Y);
    if (Kind == NegatedIdiom) {
      const bool Wrapped = PrecUnary < Parent;
      if (Wrapped)
        Out->push_back('(');
      Out->push_back('-');
      Operand(X, PrecUnary + 1);
      if (Wrapped)
        Out->push_back(')');
      T.Prec = Wrapped ? PrecPrimary : PrecUnary;
      return T;
    }
    Out->append(Kind == AbsoluteIdiom ? "__builtin_fabs"
                                      : "__builtin_copysign");
    Out->append(floatSuffix(Bytes));
    Out->push_back('(');
    Operand(X, PrecLowest);
    if (Kind != AbsoluteIdiom) {
      Out->append(", ");
      if (Kind == CopyNegatedSignIdiom) {
        Out->push_back('-');
        Operand(Y, PrecUnary + 1);
      } else {
        Operand(Y, PrecLowest);
      }
    }
    Out->push_back(')');
    T.Prec = PrecPrimary;
    return T;
  }
  // The C library's function of the format, applied to the operands.
  const auto Call = [&](const char *Name, std::initializer_list<Value> Args) {
    Out->append(Name);
    Out->append(floatSuffix(Bytes));
    Out->push_back('(');
    bool First = true;
    for (Value X : Args) {
      if (!First)
        Out->append(", ");
      First = false;
      Operand(X, PrecLowest);
    }
    Out->push_back(')');
    T.Prec = PrecPrimary;
    return T;
  };
  switch (N.Opcode) {
  case NdOp::FLOAT_ADD:
  case NdOp::FLOAT_SUB:
  case NdOp::FLOAT_MULT:
  case NdOp::FLOAT_DIV: {
    const bool Additive =
        N.Opcode == NdOp::FLOAT_ADD || N.Opcode == NdOp::FLOAT_SUB;
    const unsigned Prec = Additive ? PrecAdditive : PrecMultiplicative;
    const bool Wrapped = Prec < Parent;
    if (Wrapped)
      Out->push_back('(');
    Operand(N.A, Prec);
    Out->append(N.Opcode == NdOp::FLOAT_ADD    ? " + "
                : N.Opcode == NdOp::FLOAT_SUB  ? " - "
                : N.Opcode == NdOp::FLOAT_MULT ? " * "
                                               : " / ");
    Operand(N.B, Prec + 1);
    if (Wrapped)
      Out->push_back(')');
    T.Prec = Wrapped ? PrecPrimary : Prec;
    return T;
  }
  case NdOp::FLOAT_NEG: {
    const bool Wrapped = PrecUnary < Parent;
    if (Wrapped)
      Out->push_back('(');
    Out->push_back('-');
    // Above a unary operator, so that two minus signs stay apart.
    Operand(N.A, PrecUnary + 1);
    if (Wrapped)
      Out->push_back(')');
    T.Prec = Wrapped ? PrecPrimary : PrecUnary;
    return T;
  }
  case NdOp::FLOAT_ABS:
    return Call("__builtin_fabs", {N.A});
  case NdOp::FLOAT_SQRT:
    return Call("__builtin_sqrt", {N.A});
  case NdOp::FLOAT_CEIL:
    return Call("__builtin_ceil", {N.A});
  case NdOp::FLOAT_FLOOR:
    return Call("__builtin_floor", {N.A});
  case NdOp::FLOAT_ROUND:
    return Call("__builtin_round", {N.A});
  case NdOp::FLOAT_ROUNDEVEN:
    return Call("__builtin_roundeven", {N.A});
  case NdOp::FLOAT_MINNUM:
    return Call("__builtin_fmin", {N.A, N.B});
  case NdOp::FLOAT_MAXNUM:
    return Call("__builtin_fmax", {N.A, N.B});
  case NdOp::FLOAT_MIN:
  case NdOp::FLOAT_MAX: {
    // The smaller or larger, a NaN of either and the zero of its sign:
    // no C function of the library is this.
    Out->append(N.Opcode == NdOp::FLOAT_MIN ? "__float_min" : "__float_max");
    decimal(Bytes * 8);
    Out->push_back('(');
    Operand(N.A, PrecLowest);
    Out->append(", ");
    Operand(N.B, PrecLowest);
    Out->push_back(')');
    T.Prec = PrecPrimary;
    return T;
  }
  case NdOp::FLOAT_FMA:
    return Call("__builtin_fma", {N.A, N.B, N.C});
  case NdOp::SELECT: {
    const bool Wrapped = PrecTernary < Parent;
    if (Wrapped)
      Out->push_back('(');
    operand(N.A, PrecTernary + 1, Need::Number);
    Out->append(" ? ");
    floatValue(N.B, PrecTernary + 1, Bytes);
    Out->append(" : ");
    floatValue(N.C, PrecTernary, Bytes);
    if (Wrapped)
      Out->push_back(')');
    T.Prec = Wrapped ? PrecPrimary : PrecTernary;
    return T;
  }
  case NdOp::FLOAT_FLOAT2FLOAT:
  case NdOp::FLOAT_INT2FLOAT:
  case NdOp::FLOAT_UINT2FLOAT: {
    // A whole number widened is the wider type's literal of it, which
    // spells it as exactly.
    if (N.Opcode == NdOp::FLOAT_FLOAT2FLOAT && Values.node(N.A).Size < Bytes)
      if (const std::optional<std::string> Whole = wholeLiteral(N.A, Bytes)) {
        const bool Negative = (*Whole)[0] == '-';
        const bool Wrapped = Negative && PrecUnary < Parent;
        if (Wrapped)
          Out->push_back('(');
        Out->append(*Whole);
        if (Wrapped)
          Out->push_back(')');
        T.Prec = Negative && !Wrapped ? PrecUnary : PrecPrimary;
        return T;
      }
    const bool Wrapped = PrecUnary < Parent;
    if (Wrapped)
      Out->push_back('(');
    Out->push_back('(');
    Out->append(floatTypeName(Bytes));
    Out->push_back(')');
    if (N.Opcode == NdOp::FLOAT_FLOAT2FLOAT)
      Operand(N.A, PrecUnary);
    else
      operand(N.A, PrecUnary,
              N.Opcode == NdOp::FLOAT_INT2FLOAT ? Need::Signed : Need::Zero);
    if (Wrapped)
      Out->push_back(')');
    T.Prec = Wrapped ? PrecPrimary : PrecUnary;
    return T;
  }
  default:
    break;
  }
  T.Prec = body(V, Parent).Prec;
  return T;
}

bool FunctionPrinter::plainText(Value V) const {
  const ValueNode &N = Values.node(V);
  switch (N.Kind) {
  case ValueKind::Constant:
  case ValueKind::Entry:
  case ValueKind::Result:
  case ValueKind::Clobbered:
    return true;
  case ValueKind::Load:
    // A frame slot.
    return N.Aux == 0 && Values.isStack(N.A);
  case ValueKind::Operation:
    // A parameter read at the width the heading gives it.
    if (N.Opcode == NdOp::SUBBYTES)
      if (const ValueNode &Whole = Values.node(N.A);
          Whole.Kind == ValueKind::Entry && Whole.A < ParameterBytes.size() &&
          ParameterBytes[Whole.A] == N.Size && !padValue(Whole))
        return true;
    break;
  default:
    break;
  }
  return (Needs[V] & NeedsName) || TempOf[V] != 0;
}

/// Whether a value of \p Kind is read, computed or given by a call: the text
/// may have to name one, by how often and where it is read. A number, an
/// address of the frame and what a register holds are written as what they
/// are wherever they stand, unless a block names one where it ends.
static bool mayNeedName(ValueKind Kind) {
  switch (Kind) {
  case ValueKind::Load:
  case ValueKind::Result:
  case ValueKind::Operation:
  case ValueKind::Piece:
    return true;
  default:
    return false;
  }
}

void FunctionPrinter::define(Value V) {
  if (TempOf[V] != 0)
    return;
  const ValueNode &N = Values.node(V);
  const uint32_t Name = newTemp();
  if (!mayNeedName(N.Kind))
    NamedAtEnd.push_back(V);
  // A value of 3, 5, 6 or 7 bytes is held in the type C computes it in,
  // with nothing above its own bytes.
  const auto Holds = [&](Value Of) {
    const size_t At = Out->size();
    const Shown T = integerAssignment(Of, PrecLowest);
    if (oddBytes(N.Size) && T.Ext != Extension::Zero)
      cast(At, Out->size(), N.Size, false, T);
  };
  indent();
  if (Needs[V] & InStatements) {
    type(naturalHeld(N.Size));
    Out->push_back(' ');
    temp(Name);
    Out->append(" = ");
    Holds(N.C);
    Out->append(";\n");
    indent();
    Out->append("if (");
    condition(N.A, false, PrecLowest);
    Out->append(") ");
    temp(Name);
    Out->append(" = ");
    Holds(N.B);
    Out->append(";\n");
    TempOf[V] = Name;
    return;
  }
  if (V < FloatOf.size() && FloatOf[V]) {
    Out->append(floatTypeName(FloatOf[V]));
    Out->push_back(' ');
    temp(Name);
    Out->append(" = ");
    floatValue(V, PrecLowest, FloatOf[V]);
  } else {
    type(naturalHeld(N.Size));
    Out->push_back(' ');
    temp(Name);
    Out->append(" = ");
    const size_t At = Out->size();
    const Shown T = Image.AArch64LinuxKernel && pointerText(V)
                        ? numberOperand(V, PrecLowest)
                        : body(V, PrecLowest);
    if (oddBytes(N.Size) && T.Ext != Extension::Zero)
      cast(At, Out->size(), N.Size, false, T);
  }
  Out->append(";\n");
  TempOf[V] = Name;
}

void FunctionPrinter::prepare(Value Root) {
  // Most of what a statement reads has no such value inside.
  if (NamedLate || (Needs[Root] & NamesInside))
    prepareInside(Root);
}

void FunctionPrinter::prepareInside(Value Root) {
  // The values inside the root that need a name and have none, lowest
  // first: a value's operands come before it.
  Named.clear();
  Work.clear();
  Work.push_back(Root);
  while (!Work.empty()) {
    const Value V = Work.back();
    Work.pop_back();
    if (PreparedIn[V] == Stamp || TempOf[V] != 0 ||
        !(NamedLate || (Needs[V] & NamesInside)) ||
        (Protected && Touches[V] == IntactZero))
      continue;
    PreparedIn[V] = Stamp;
    const ValueNode &N = Values.node(V);
    if (Needs[V] & NeedsName)
      Named.push_back(V);
    switch (N.Kind) {
    case ValueKind::Load:
      Work.push_back(N.A);
      break;
    case ValueKind::Operation:
      Work.push_back(N.A);
      if (N.B != NoValue)
        Work.push_back(N.B);
      if (N.C != NoValue)
        Work.push_back(N.C);
      break;
    case ValueKind::Piece:
      Work.push_back(N.A);
      Work.push_back(N.B);
      break;
    default:
      break;
    }
  }
  llvm::sort(Named);
  for (Value V : Named)
    if (TempOf[V] == 0)
      define(V);
}

uint32_t FunctionPrinter::sameOrder(uint32_t Order) const {
  for (const auto &[After, Before] : SameOrder)
    if (After == Order)
      return Before;
  return Order;
}

void FunctionPrinter::reference(Value Root, uint32_t Order) {
  const ValueNode *const Nodes = Values.nodes().data();
  if (!mayNeedName(Nodes[Root].Kind))
    return;
  uint32_t *const In = MarkedIn.data(), *const Count = Uses.data();
  uint32_t *const Under = LastOrder.data(), *const Temp = TempOf.data();
  uint8_t *const Need = Needs.data();
  const uint8_t *const Read = Reads.data();
  const uint8_t *const Touch = Protected ? Touches.data() : nullptr;
  const uint32_t Now = Stamp;
  // Entries carry a flag for a visit that only looks for reads made stale:
  // it does not count as a use.
  constexpr uint64_t Again = uint64_t(1) << 32;
  Queue.clear();
  Work.clear();
  for (uint64_t Entry = Root;;) {
    // The operand to go on with, the last one: the others wait.
    uint64_t Next = NoValue;
    const Value V = static_cast<Value>(Entry);
    const bool First = In[V] != Now;
    // What a slot of the frame was just given is read as the slot: nothing
    // of the value is computed for this.
    if (!(Touch && Touch[V] == IntactZero) && (First || Temp[V] < HeldBase)) {
      if (First) {
        In[V] = Now;
        Count[V] = 0;
        Need[V] = 0;
        Temp[V] = 0;
        Marked.push_back(V);
      }
      Count[V] += !(Entry & Again);
      if (First || ((Read[V] & ReadsMemory) && !(Need[V] & CheckedLoads) &&
                    Under[V] != Order)) {
        if (!First)
          Work.push_back(V);
        Under[V] = Order;
        const uint64_t Flag = First ? 0 : Again;
        const auto Visit = [&](Value Operand) {
          if (Operand == NoValue || !mayNeedName(Nodes[Operand].Kind))
            return;
          if (Next != NoValue)
            Queue.push_back(Next);
          Next = Operand | Flag;
        };
        const ValueNode &N = Nodes[V];
        switch (N.Kind) {
        case ValueKind::Load:
          if (const uint32_t Made = sameOrder(N.B);
              Made != Order && !(Need[V] & StaleRead)) {
            Need[V] |= StaleRead | NeedsName;
            Stale.emplace_back(Made, V);
          }
          Visit(N.A);
          break;
        case ValueKind::Operation:
          Visit(N.A);
          Visit(N.B);
          Visit(N.C);
          break;
        case ValueKind::Piece:
          Visit(N.A);
          Visit(N.B);
          break;
        case ValueKind::Result:
          if (First)
            ResultsUsed.emplace_back(N.A, V);
          break;
        default:
          break;
        }
      }
    }
    if (Next == NoValue) {
      if (Queue.empty())
        break;
      Next = Queue.back();
      Queue.pop_back();
    }
    Entry = Next;
  }
  // Once all loads in an expression have names at their original orders,
  // later stores cannot make any more of its reads stale. Check the values
  // we revisited, operands first where possible. A held frame value may
  // have cut the walk short, so a second visit alone is insufficient.
  const auto Covered = [&](Value V) {
    return !(Read[V] & ReadsMemory) ||
           (In[V] == Now && (Need[V] & CheckedLoads));
  };
  for (const Value V : llvm::reverse(Work)) {
    const ValueNode &N = Nodes[V];
    if (!Covered(N.A))
      continue;
    if (N.Kind == ValueKind::Load) {
      if (!(Need[V] & StaleRead))
        continue;
    } else if (!Covered(N.B) ||
               (N.Kind == ValueKind::Operation && !Covered(N.C))) {
      continue;
    }
    Need[V] |= CheckedLoads;
  }
}

void FunctionPrinter::settleMarked() {
  // Name what is used more than once and what nests too deep. A value's
  // depth is counted from its operands', so each is settled after the
  // operands the block marked with it. Taken as they were marked, last
  // first, most values find theirs settled, since a value is marked before
  // what it is made of; one that shares an operand with a value marked
  // earlier waits for it.
  const ValueNode *const Nodes = Values.nodes().data();
  const uint32_t *const In = MarkedIn.data(), *const Count = Uses.data();
  uint8_t *const Need = Needs.data(), *const Deep = Depth.data();
  const uint32_t Now = Stamp;
  NamedLate = false;
  llvm::SmallVector<Value, 16> Waiting;
  for (const Value Root : llvm::reverse(Marked)) {
    Value V = Root;
    for (;; V = Waiting.pop_back_val()) {
      // An operand two values wait for is settled for the first.
      if (!(Need[V] & Settled)) {
        const ValueNode &N = Nodes[V];
        unsigned Deepest = 0;
        uint8_t Inside = 0;
        bool Waits = false;
        const auto Under = [&](Value Operand) {
          if (Operand == NoValue)
            return;
          const uint8_t Of = Need[Operand];
          if (In[Operand] == Now) {
            if (!(Of & Settled)) {
              if (!Waits)
                Waiting.push_back(V);
              Waits = true;
              Waiting.push_back(Operand);
              return;
            }
            Inside |= Of;
          } else if (Nodes[Operand].Kind == ValueKind::Result) {
            return;
          }
          // A result of a call settles at no depth. What another block left
          // of a value this one did not mark counts as it is.
          if (!(Of & NeedsName))
            Deepest = std::max<unsigned>(Deepest, Deep[Operand]);
        };
        switch (N.Kind) {
        case ValueKind::Load:
          Under(N.A);
          break;
        case ValueKind::Operation:
          Under(N.A);
          Under(N.B);
          Under(N.C);
          break;
        case ValueKind::Piece:
          Under(N.A);
          Under(N.B);
          break;
        default:
          break;
        }
        if (Waits)
          continue;
        Need[V] |= Settled;
        if (N.Kind == ValueKind::Result) {
          Deep[V] = 0;
        } else {
          // What a choice gives, where it is read more than once and is no
          // plain name, has a name: the bytes of a variable the choice tests
          // and gives are otherwise written twice, once inside the choice.
          const bool Choice =
              N.Kind == ValueKind::Operation && N.Opcode == NdOp::SELECT;
          if (Choice)
            for (const Value Given : {N.B, N.C})
              if (Given != NoValue && Count[Given] > 1 &&
                  !(Need[Given] & NeedsName) && !Values.isConstant(Given) &&
                  !plainText(Given) && !isCheap(Given, /*Slots=*/false)) {
                Need[Given] |= NeedsName;
                NamedLate = true;
              }
          if (isCheap(V)) {
            Deep[V] = static_cast<uint8_t>(Deepest);
          } else if (spreadsMask(V)) {
            // The accesses to memory that read it take the mask itself, which
            // has the name.
            if (Count[V] > 1 && !(Need[N.A] & NeedsName) &&
                !Values.isConstant(N.A) && !isCheap(N.A, /*Slots=*/false)) {
              Need[N.A] |= NeedsName;
              NamedLate = true;
              Deepest = 0;
            }
            Deep[V] = static_cast<uint8_t>(Deepest);
          } else {
            if (Count[V] > 1 || Deepest + 1 > limits::kMaxExpressionDepth)
              Need[V] |= NeedsName;
            // A choice that gives a number where its condition fails and a
            // plain value where it holds is two statements: the number, and
            // the value under the condition.
            if (Choice && !(V < FloatOf.size() && FloatOf[V]) &&
                Values.isConstant(N.C) &&
                Nodes[N.C].Aux == ValueGraph::NotAddress && plainText(N.B))
              Need[V] |= NeedsName | InStatements;
            Deep[V] =
                (Need[V] & NeedsName) ? 0 : static_cast<uint8_t>(Deepest + 1);
          }
          if ((Need[V] & NeedsName) || (Inside & NamesInside))
            Need[V] |= NamesInside;
        }
      }
      if (Waiting.empty())
        break;
    }
  }
}

void FunctionPrinter::followingTransfer(const Statement &S) {
  Out->append("goto ");
  callee(S);
  if (S.MissingStackInput) {
    Out->append("; // x87 argument unavailable on fallthrough\n");
    return;
  }
  Out->append(S.Kind == StatementKind::RunsInto
                  ? "; // runs on into the function that follows\n"
                  : "; // stack cleanup unknown, transfer not followed\n");
}

llvm::StringRef FunctionPrinter::importCalled(const Statement &S) const {
  if (S.A != NoValue)
    return {};
  if (S.BoundModuleImport)
    return Image.findImportStubAt(S.Target)->Name;
  if (const std::string *Import = Names.importAt(S.Target))
    return *Import;
  return {};
}

/// An instruction can carry x0 on to another block even when the call
/// returns nothing. Print that register as the machine value left after
/// the call. A source-level void expression cannot supply it.
void FunctionPrinter::callExpression(const Statement &S, bool AsBits) {
  const bool Direct = AsBits && Image.Arch == Arch::AArch64 &&
                      Image.AArch64LinuxKernel && S.A == NoValue &&
                      !S.ThroughSlot && Flow->facts();
  const bool LeftInRegister =
      Direct && (Flow->facts()->VoidResults.contains(S.Target) ||
                 (EmptyResults && EmptyResults->contains(S.Target)));
  if (Direct && !LeftInRegister && !EmptyResults && !Dry &&
      Flow->facts()->CheckKernelCalls)
    ValueResultReads.push_back(S.Target);
  if (LeftInRegister)
    Out->push_back('(');
  callee(S, AsBits && !LeftInRegister);
  arguments(S);
  if (LeftInRegister) {
    if (!Dry)
      VoidResultReads.push_back(S.Target);
    Out->append(", __left_by_call(");
    cellName(Registers.IntegerResult);
    Out->append("))");
  }
}

void FunctionPrinter::callee(const Statement &S, bool AsBits) {
  if (Image.Arch == Arch::SPU && S.Kind == StatementKind::Call &&
      S.A != NoValue) {
    Out->append(spelledIntrinsic(intrinsicName(Intrinsic::SPUCallIndirect)));
    return;
  }
  if (S.A != NoValue) {
    // Without a mask the machine applies to the address anyway.
    Out->append("(*");
    value(jumpTarget(Values, Registers, S.A), PrecUnary);
    Out->push_back(')');
    return;
  }
  // Reinterpret the declared low bytes before a wider register, a test
  // or a forwarding caller uses them. C's implicit sign extension would
  // otherwise invent high bits that the declaration never specified.
  if (AsBits && Image.AArch64LinuxKernel && Flow->facts()) {
    const auto *Facts = Flow->facts()->find(S.Target, S.ThroughSlot);
    const auto *D = Facts ? Facts->Stated : nullptr;
    // The expression still supplies x0 bits to the original instruction.
    if (!D && !S.ThroughSlot &&
        Flow->facts()->KernelPointerResults.contains(S.Target)) {
      Out->push_back('(');
      type(Registers.AddressBytes);
      Out->push_back(')');
    }
    unsigned Signed = 0;
    if (D && D->ResultSigned && D->Returns == StatedFunction::Result::Integer)
      Signed = D->ResultBytes;
    else if (!D && !S.ThroughSlot &&
             Flow->facts()->SignedKernelResults.contains(S.Target))
      Signed = 4;
    if (Signed && (S.Kind == StatementKind::Call || !ResultBytes ||
                   Signed < ResultBytes)) {
      Out->push_back('(');
      type(Signed);
      Out->push_back(')');
    }
  }
  if (const llvm::StringRef Import = importCalled(S); !Import.empty()) {
    Out->append(Import);
    return;
  }
  if (S.ThroughSlot) {
    Out->append("(*g_");
    hex(S.Target);
    Out->push_back(')');
    return;
  }
  if (const std::string *Known = Names.functionAt(S.Target)) {
    Out->append(*Known);
    return;
  }
  // The ARM64EC function an x64 thunk stands for has the thunk's stated
  // name, with the `#` ARM64EC names its code with; a thunk no table names
  // lends none.
  if (Function && coff_loader::entersARM64EC(Image, S.Target) &&
      Image.hybridRedirection(Function->Entry) == S.Target)
    if (const std::string *Thunk = Names.functionAt(Function->Entry);
        Thunk && !automaticName(*Thunk, Function->Entry)) {
      Out->push_back('#');
      Out->append(*Thunk);
      return;
    }
  // The image's x64 code its ARM64EC code goes on in has the name the
  // image exports it by.
  if (Registers.inCheckedX64Code(S.Target))
    if (const Export *Exported = Image.findExportAt(S.Target);
        Exported && !Exported->Name.empty()) {
      Out->append(Exported->Name);
      return;
    }
  Out->append("sub_");
  hex(S.Target);
}

llvm::StringRef FunctionPrinter::jumpNote(va_t Target) const {
  if (coff_loader::entersARM64EC(Image, Target))
    return "; // goes on in the image's ARM64EC code, which its AArch64 view "
           "reads\n";
  if (Registers.inCheckedX64Code(Target))
    return "; // goes on in the image's x64 code through its exit thunk, "
           "which its x64 view reads\n";
  return "; // jumps there\n";
}

void FunctionPrinter::arguments(const Statement &S) {
  if (Image.Arch == Arch::SPU && S.Kind == StatementKind::Call &&
      S.A != NoValue) {
    Out->push_back('(');
    value(S.A, PrecLowest);
    Out->push_back(')');
    return;
  }
  const llvm::ArrayRef<Value> Operands = Body->operands(S);
  const ArgumentShape Shape = Flow->arguments(S);
  Out->push_back('(');
  bool First = true;
  // \p In is the cell an argument is passed in where the ones before it
  // do not say so.
  auto Argument = [&](Value V, uint32_t In = UINT32_MAX, bool FloatCell = false,
                      bool Pointer = false) {
    if (!First)
      Out->append(", ");
    First = false;
    if (In != UINT32_MAX) {
      Out->append("/* ");
      cellName(In);
      Out->append(" */ ");
    }
    // A floating cell passes a floating value as it is, and a parameter
    // the library declares a pointer is passed a pointer read as one.
    if (FloatCell && V < FloatOf.size() && FloatOf[V])
      floatValue(V, PrecLowest, FloatOf[V]);
    else if (!Pointer || !pointerLoad(V, Pointee::Nothing))
      value(V, PrecLowest);
  };
  if (const Value Bytes = stackProbeBytes(S); Bytes != NoValue) {
    Argument(Bytes, Registers.IntegerResult);
    Out->push_back(')');
    return;
  }
  // The integer argument positions a routine of the library takes a
  // pointer at.
  uint8_t LibraryPointers = 0;
  if (const CalleeFacts *Callee =
          Flow->facts() && !importCalled(S).empty()
              ? Flow->facts()->find(S.Target, S.ThroughSlot)
              : nullptr)
    for (unsigned K = 0; K < kParameterFacts; ++K)
      if (Callee->Parameters[K].Uses &
          (ParameterFact::IsString | ParameterFact::IsPointer))
        LibraryPointers |= uint8_t(1) << K;
  if (Shape.ResultAddress) {
    // The address the result goes to comes first. Where the callee has no
    // heading that says which register it is, the call does.
    const CalleeFacts *Callee =
        Flow->facts() && S.A == NoValue
            ? Flow->facts()->find(S.Target, S.ThroughSlot)
            : nullptr;
    Argument(Operands[Registers.IntegerArguments.size() +
                      Registers.FloatArguments.size()],
             !Callee || !Callee->ResultAddressKnown ? Registers.ResultAddress
                                                    : UINT32_MAX);
  }
  // A format names the further arguments in the order the call passes
  // them, the integer and the floating ones each in the next register of
  // their own kind, and past those in the words on the stack.
  if (S.FormatIntegers && !Shape.ResultAddress && !S.MissingStackInput)
    if (const CalleeFacts *Callee =
            Flow->facts() && S.A == NoValue
                ? Flow->facts()->find(S.Target, S.ThroughSlot)
                : nullptr;
        Callee && Callee->Format)
      if (Flow->facts()) {
        const std::optional<FormatArguments> Named =
            passedFormat(Image, Values, *Body, *Flow->facts(), Registers,
                         Operands[Callee->Format - 1]);
        const unsigned Integers = Registers.IntegerArguments.size();
        const unsigned Floats = Registers.positionalFloats();
        const unsigned Past =
            S.FormatIntegers > Integers ? S.FormatIntegers - Integers : 0;
        if (Named && Callee->Format + Named->integers() == S.FormatIntegers &&
            Named->floats() == S.FormatFloats && Named->floats() <= Floats &&
            Past == S.StackArguments) {
          for (unsigned I = 0; I < Callee->Format; ++I)
            Argument(Operands[I]);
          unsigned Integer = Callee->Format, Floating = 0, Word = 0;
          for (unsigned K = 0; K < Named->Count; ++K) {
            if ((Named->Floating >> K) & 1)
              Argument(Operands[Integers + Floating++], UINT32_MAX,
                       /*FloatCell=*/true);
            else if (Integer < Integers)
              Argument(Operands[Integer++]);
            else
              Argument(Operands[Operands.size() - S.StackArguments + Word++]);
          }
          Out->push_back(')');
          return;
        }
      }
  // The argument after one the call leaves out says where it is. Where a
  // position has one register for both kinds, the one after a floating
  // argument is where the reader counts it.
  llvm::StringRef Format;
  if (Image.AArch64LinuxKernel && S.A == NoValue && !S.ThroughSlot &&
      !Shape.ResultAddress && Flow->facts() && !Operands.empty()) {
    const auto *Callee = Flow->facts()->find(S.Target, false);
    const auto *Decl = Callee ? Callee->Stated : nullptr;
    const auto V = Operands.front();
    if (Decl && Decl->Variadic && V != NoValue && Values.isConstant(V) &&
        Values.node(V).Aux == ValueGraph::IsAddress) {
      Format = Image.AArch64LinuxKernel->formatString(Image, S.Target, 0,
                                                      Values.constantBits(V));
      if (Format.size() > limits::kMaxQuotedString)
        Format = {};
    }
  }
  unsigned Expected = 0;
  const auto Gaps = Flow->kernelGaps(S);
  forEachRegisterArgument(Registers, Shape, [&](bool Floating, unsigned I) {
    if (!Floating && Shape.IntegerPairs) {
      if (I && ((Shape.IntegerPairs >> (I - 1)) & 1))
        return;
      if ((Shape.IntegerPairs >> I) & 1) {
        if (!First)
          Out->append(", ");
        First = false;
        Out->append("(int64_t)((uint64_t)(uint32_t)(");
        value(Operands[I + Registers.LittleEndian], PrecLowest);
        Out->append(") << 32 | (uint32_t)(");
        value(Operands[I + !Registers.LittleEndian], PrecLowest);
        Out->append("))");
        Expected = I + 2;
        return;
      }
    }
    const bool Counted = !Floating || Registers.SharesArgumentPositions;
    const uint32_t Cell =
        Floating ? Registers.FloatArguments[I] : Registers.IntegerArguments[I];
    if (!Floating && I < 8 && ((Gaps.mask() >> I) & 1)) {
      if (!First)
        Out->append(", ");
      First = false;
      Out->append((Gaps.Unused >> I) & 1 ? "/* unused */ "
                                         : "/* unspecified */ ");
      cellName(Cell);
    } else if (!Floating && !I && !Format.empty()) {
      if (!First)
        Out->append(", ");
      First = false;
      appendQuoted(*Out, Format);
    } else {
      Argument(Operands[(Floating ? Registers.IntegerArguments.size() : 0) + I],
               Counted && I != Expected ? Cell : UINT32_MAX, Floating,
               !Floating && I < kParameterFacts &&
                   ((LibraryPointers >> I) & 1));
    }
    if (Counted)
      Expected = I + 1;
  });
  if (S.MissingStackInput) {
    if (!First)
      Out->append(", ");
    Out->append("__unknown_st0() /* x87 argument unavailable */");
    First = false;
  }
  // The words passed on the stack, the one at the stack pointer first. A
  // word the callee does not take is passed as nothing, and the one after
  // it says which word of the callee's it is.
  bool WordLeftOut = false;
  for (unsigned K = 0; K < S.StackArguments; ++K) {
    const Value V = Operands[Operands.size() - S.StackArguments + K];
    if (V == NoValue) {
      WordLeftOut = true;
      continue;
    }
    if (WordLeftOut) {
      if (!First)
        Out->append(", ");
      First = true;
      Out->append("/* stack_");
      hex(uint64_t(K) * Registers.AddressBytes +
          Registers.StackArgumentsAtEntry);
      Out->append(" */ ");
      WordLeftOut = false;
    }
    Argument(V);
  }
  // A local SPU read sees the values prepared by this caller but
  // cannot count registers passed through unchanged.
  if (Image.Arch == Arch::SPU) {
    const CalleeFacts *Known =
        Flow->facts() && S.A == NoValue
            ? Flow->facts()->find(S.Target, S.ThroughSlot)
            : nullptr;
    if (!Known || !Known->ArgumentsKnown) {
      if (!First)
        Out->push_back(' ');
      Out->append("/* argument count unknown */");
    }
  }
  Out->push_back(')');
}

bool FunctionPrinter::spreadsMask(Value V) const {
  const uint8_t Code = Values.elementsOf(V);
  return Code && (elementOperation(Code).Does == ElementOperation::Signs ||
                  elementOperation(Code).Does == ElementOperation::Ones);
}

bool FunctionPrinter::maskedAccess(const Statement &S) {
  const MaskedMemory Access =
      Registers.ReadsMasked ? Registers.ReadsMasked(S.Target) : MaskedMemory();
  const llvm::ArrayRef<Value> Operands = Body->operands(S);
  if (!Access.ElementBytes || S.Space != 0 ||
      Operands.size() != (Access.Writes ? 3u : 2u))
    return false;
  // An instruction with a mask of bits spreads them out to a vector.
  const Value By = Operands[1];
  const unsigned Bytes = Values.node(By).Size;
  const bool Spread =
      spreadsMask(By) && !isNamed(By) &&
      fast::elementBytes(Values.elementsOf(By)) == Access.ElementBytes;
  std::string Name = Registers.NameMasked(Access, Bytes, Spread);
  // C has a function that takes a mask of bits for every vector, and one that
  // gives the highest bits of one.
  const bool Gathers = Name.empty();
  if (Gathers)
    Name = Registers.NameMasked(Access, Bytes, /*ByBits=*/true);
  const auto Mask = [&] {
    if (!Gathers) {
      operand(Spread ? Values.node(By).A : By, PrecLowest, Need::Number);
      return;
    }
    Out->append(
        Registers.NameOf(ValueGraph::ElementNames |
                             elementCode(ElementOperation::Gathered,
                                         NdOp::INT_OR, Access.ElementBytes),
                         Bytes));
    Out->push_back('(');
    operand(By, PrecLowest, Need::Number);
    Out->push_back(')');
  };
  Out->append(Name);
  Out->push_back('(');
  // One that reads under a mask of bits takes the mask first.
  const bool MaskFirst = (Spread || Gathers) && !Access.Writes;
  if (MaskFirst) {
    Mask();
    Out->append(", ");
  }
  operand(Operands[0], PrecLowest, Need::Number);
  if (!MaskFirst) {
    Out->append(", ");
    Mask();
  }
  if (Access.Writes) {
    Out->append(", ");
    operand(Operands[2], PrecLowest, Need::Number);
  }
  Out->push_back(')');
  return true;
}

void FunctionPrinter::carriedTemp(const Assignment &A) {
  // A result declared as bits, carried out in a floating cell, is read as
  // the cell's type.
  if (A.Cell < CellFloat.size() && CellFloat[A.Cell] &&
      BitTemps.count(A.Temp)) {
    Out->append("__builtin_bit_cast(");
    Out->append(floatTypeName(CellFloat[A.Cell]));
    Out->append(", ");
    temp(A.Temp);
    Out->push_back(')');
    return;
  }
  temp(A.Temp);
}

void FunctionPrinter::statement(const Statement &S, uint32_t Index,
                                size_t &NextUsedResult) {
  // A branch and a computed jump are written where the block ends.
  if (S.Kind == StatementKind::Gap && S.hasUnknownSuccessor())
    return; // Written after the register assignments at the end of the path.
  if (S.Kind != StatementKind::Branch && S.Kind != StatementKind::ComputedJump)
    mark(S.Address);
  // Its results the block's text refers to, by their number.
  struct NamedResult {
    uint32_t Number = 0;
    uint32_t Temp = 0;
    Value V = NoValue;
  };
  llvm::SmallVector<NamedResult, 4> Results;
  auto Numbered = [&](uint32_t Number) -> NamedResult & {
    for (NamedResult &R : Results)
      if (R.Number == Number)
        return R;
    return Results.emplace_back(NamedResult{Number});
  };
  auto NameResults = [&] {
    // A result a register carries out of the block already has its name.
    for (const Assignment &A : Pending)
      if (A.V == NoValue && A.Statement == Index && A.Temp != 0)
        Numbered(A.Number).Temp = A.Temp;
    while (NextUsedResult < ResultsUsed.size()) {
      const auto [Owner, V] = ResultsUsed[NextUsedResult];
      if (Owner > Index)
        break;
      ++NextUsedResult;
      if (Owner != Index)
        continue;
      NamedResult &R = Numbered(Values.node(V).B);
      if (R.Temp == 0)
        R.Temp = newTemp();
      TempOf[V] = R.Temp;
      R.V = V;
    }
    llvm::sort(Results, [](const NamedResult &A, const NamedResult &B) {
      return A.Number < B.Number;
    });
  };
  const auto AssignsPrimary = [&] {
    return !Results.empty() && Results.front().Number == 0;
  };
  auto Assign = [&](unsigned Size) {
    if (AssignsPrimary()) {
      const NamedResult &R = Results.front();
      // Ten bytes are x87's: a long double.
      if (isFloatFormat(Size) && Size == 10) {
        Out->append(floatTypeName(Size));
      } else {
        type(Size ? Size : 8);
        // Declared as bits though read as a float, as a result an integer
        // register brings back under a convention without floating
        // registers is: a read as a float reads the bits.
        if (R.V != NoValue && R.V < FloatOf.size() && FloatOf[R.V])
          BitTemps.insert(R.Temp);
      }
      Out->push_back(' ');
      temp(R.Temp);
      Out->append(" = ");
    }
  };
  auto Others = [&] {
    for (const NamedResult &R : Results) {
      if (R.Number == 0)
        continue;
      indent();
      if (R.Number >= ValueGraph::OtherResults) {
        // One of an instruction's, called by the register it is left in.
        const unsigned Bytes = Values.node(R.V).Size;
        type(Bytes);
        Out->push_back(' ');
        temp(R.Temp);
        Out->append(" = __result_");
        const uint32_t Cell = R.Number - ValueGraph::OtherResults;
        const char *Name =
            Cell < Registers.CellCount && Registers.Target->GetRegName
                ? Registers.Target->GetRegName(Registers.cellOffset(Cell),
                                               static_cast<uint16_t>(Bytes))
                : nullptr;
        if (Name && *Name && Name[0] != '?')
          Out->append(llvm::StringRef(Name).lower());
        else if (Cell < Registers.CellCount)
          Out->append(registerName(Cell));
        else
          decimal(Cell - Registers.CellCount);
        Out->append("();\n");
        continue;
      }
      // Of the type its readers read it as: a floating result only read
      // as bits is bits.
      const bool Floating = R.Number == ValueGraph::FloatResult;
      const uint32_t Cell =
          Floating ? Registers.FloatResult : Registers.IntegerResultHigh;
      const unsigned CellType =
          Floating && Cell < CellFloat.size() ? CellFloat[Cell] : 0;
      unsigned Float = CellType;
      if (CellType && CellType == Registers.cellBytes(Cell) && R.V != NoValue &&
          R.V < FloatOf.size() && !FloatOf[R.V]) {
        Float = 0;
        BitTemps.insert(R.Temp);
      }
      if (Float)
        Out->append(floatTypeName(Float));
      else
        type(Registers.cellBytes(Cell));
      Out->push_back(' ');
      temp(R.Temp);
      Out->append(Floating ? " = __float_result();\n"
                           : " = __second_result();\n");
    }
  };

  if (Saves[Index] || Flow->storesUnread(Index))
    return;
  switch (S.Kind) {
  case StatementKind::Store: {
    // Written with the call whose result it stores.
    if (Index && llvm::is_contained(StoredResults, Index - 1))
      break;
    indent();
    // A floating value is written through a pointer of its type.
    const unsigned Float =
        S.B < FloatOf.size() && FloatOf[S.B] == S.Size ? FloatOf[S.B] : 0;
    const auto [Base, Subscript] = frameByteIndex(Values, S);
    const auto Buffer =
        Base ? SlotBytes.find(Values.stackOffset(Base)) : SlotBytes.end();
    if (Buffer != SlotBytes.end() && Buffer->second.Array && !TempOf[S.A] &&
        !TempOf[Base] && !Float) {
      const int64_t Start = Buffer->second.Container;
      const uint64_t Delta = static_cast<uint64_t>(Buffer->first - Start);
      slot(Start);
      Out->push_back('[');
      operand(Subscript, Delta ? PrecAdditive : PrecLowest, Need::Zero);
      if (Delta) {
        Out->append(" + ");
        decimal(Delta);
      }
      Out->push_back(']');
    } else {
      memory(S.A, S.Size, S.Space, Float);
    }
    Out->append(" = ");
    // A variable the text declares a pointer is given one, and so is an
    // element that is one.
    Pointee To = Pointee::None;
    if (!Float && S.Space == 0 && S.Size == Registers.AddressBytes) {
      if (!Values.isStack(S.A))
        To = pointeeAt(S.A);
      else if (const auto Slot = SlotBytes.find(Values.stackOffset(S.A));
               Slot != SlotBytes.end())
        To = Slot->second.Points;
    }
    if (Float)
      floatValue(S.B, PrecLowest, Float);
    else if (To != Pointee::None)
      pointerValue(S.B, To);
    else {
      UpdatedWith = S.B;
      UpdatedAt = S.A;
      UpdatedBytes = S.Size;
      integerAssignment(S.B, PrecLowest);
      UpdatedWith = NoValue;
    }
    Out->append(";\n");
    break;
  }
  case StatementKind::Call: {
    const bool Stored = llvm::is_contained(StoredResults, Index);
    if (Stored) {
      // The slot the next statement stores its result in takes it here.
      while (NextUsedResult < ResultsUsed.size() &&
             ResultsUsed[NextUsedResult].first <= Index)
        ++NextUsedResult;
      const Statement &Store = Body->Statements[Index + 1];
      indent();
      memory(Store.A, Store.Size, Store.Space);
      Out->append(" = ");
    } else {
      NameResults();
      indent();
      Assign(S.Size);
    }
    callExpression(S, /*AsBits=*/Stored || AssignsPrimary());
    Out->push_back(';');
    if (S.NeverReturns)
      Out->append(" // does not return");
    else if (S.PrintedCleanup == Statement::Cleanup::Unused)
      Out->append(
          " // stack cleanup unknown, stack pointer replaced before use");
    else if (S.PrintedCleanup == Statement::Cleanup::Symbolic)
      Out->append(" // stack cleanup unknown, stack pointer kept symbolic");
    else if (S.PrintedCleanup == Statement::Cleanup::Conditional)
      Out->append(" // Callee return unverified. Continuation assumes the "
                  "stack position required by this caller.");
    Out->push_back('\n');
    Others();
    break;
  }
  case StatementKind::Intrinsic: {
    NameResults();
    const auto Which = static_cast<Intrinsic>(S.Target);
    // An entry register is a snapshot. A copy to the link can feed
    // only the preferred word to a call, leaving no device lanes live.
    if (Image.Arch == Arch::SPU && Which == Intrinsic::SPUEntryRegister &&
        Results.empty())
      break;
    indent();
    Assign(S.Size);
    if (Which == Intrinsic::Brk && Image.AArch64LinuxKernel &&
        Image.AArch64LinuxKernel->isWarningAt(S.Address, Image)) {
      const auto Operands = Body->operands(S);
      if (Operands.size() == 1 &&
          Values.asConstant(Operands.front()) == kAArch64LinuxBugBreakCode) {
        Out->append(aarch64BreakC(kAArch64LinuxBugBreakCode));
        Out->append(";\n");
        Others();
        break;
      }
    }
    // A status register instruction keeps the register and the fields it
    // names as a number: it is written as the instruction itself, with the
    // word an MSR writes after it.
    if (Which == Intrinsic::ArmMrs || Which == Intrinsic::ArmMsr ||
        Which == Intrinsic::ArmCps) {
      const llvm::ArrayRef<Value> Operands = Body->operands(S);
      std::string Text;
      if (!Operands.empty())
        if (const std::optional<uint64_t> Field =
                Values.asConstant(Operands[0]))
          Text = armStatusInstructionAsm(Which, *Field);
      if (!Text.empty() &&
          Operands.size() == (Which == Intrinsic::ArmMsr ? 2u : 1u)) {
        if (const size_t Operand = Text.find("$0");
            Operand != std::string::npos)
          Text[Operand] = '%';
        Out->append("__asm__(\"");
        Out->append(Text);
        Out->push_back('"');
        if (Which == Intrinsic::ArmMsr) {
          Out->append(", ");
          operand(Operands[1], PrecLowest, Need::Number);
        }
        Out->append(");\n");
        Others();
        break;
      }
    }
    const llvm::ArrayRef<Value> Operands = Body->operands(S);
    if (Which == Intrinsic::MIPSTrapIf && !S.Size && Operands.size() == 1 &&
        Values.node(Operands.front()).Size == 1) {
      if (!isUnconditionalTrapIntrinsic(Which,
                                        Values.asConstant(Operands.front()))) {
        Out->append("if (");
        condition(Operands.front(), false, PrecLowest);
        Out->append(") ");
      }
      Out->append("__builtin_trap();\n");
      Others();
      break;
    }
    // A division nothing reads what it gives of still stops the program
    // where its operands do not allow it.
    if (Registers.ChecksDivision && Registers.ChecksDivision(S.Target) &&
        Operands.size() == 3) {
      const Need Each =
          Values.asConstant(Operands[2]) == uint64_t(X86DivKind::Signed)
              ? Need::Signed
              : Need::Zero;
      Out->append("(void)(");
      operand(Operands[0], PrecMultiplicative, Each);
      Out->append(" / ");
      operand(Operands[1], PrecMultiplicative + 1, Each);
      Out->append(");\n");
      Others();
      break;
    }
    if (maskedAccess(S)) {
      Out->append(";\n");
      Others();
      break;
    }
    const llvm::StringRef Name = intrinsicName(Which);
    // One that is a line of assembly is written as that line.
    if (Name.starts_with(".") && Operands.empty()) {
      Out->append("__asm__(\"");
      Out->append(Name.str());
      Out->append("\");\n");
      Others();
      break;
    }
    Out->append(spelledIntrinsic(Name));
    Out->push_back('(');
    const bool AsWide = Registers.ChangesAsWide &&
                        Registers.ChangesAsWide(S.Target) &&
                        Operands.size() > 1;
    for (size_t I = 0; I < Operands.size(); ++I) {
      if (I)
        Out->append(", ");
      // A mapped address can also be a device offset or the next SPU
      // PC. Keep this use numeric without changing other uses of the
      // same constant, such as a pointer passed to a function.
      if (Image.Arch == Arch::SPU &&
          Values.node(Operands[I]).Kind == ValueKind::Constant) {
        if (const auto Effect = spu::effect(Which);
            Effect && I < Effect->wordInputs()) {
          literal(Values.constantBits(Operands[I]));
          continue;
        }
      }
      if (I == 0 && AsWide)
        pointerTo(Operands[0], Values.node(Operands[1]).Size, S.Space);
      else if (Values.node(Operands[I]).Size == 10)
        floatValue(Operands[I], PrecLowest, 10);
      else
        operand(Operands[I], PrecLowest, Need::Number);
    }
    Out->append(");\n");
    Others();
    break;
  }
  case StatementKind::DeviceAccess: {
    const bool Read = S.Opcode == NdOp::LOAD;
    if (Read)
      NameResults();
    indent();
    if (Read) {
      if (AssignsPrimary())
        Assign(S.Size);
      else
        Out->append("(void)");
    }
    Out->append("*(volatile ");
    type(S.Size);
    Out->append(" *)");
    const auto Operands = Body->operands(S);
    if (const auto At = Values.asConstant(Operands.front())) {
      Out->append("0x");
      Out->append(llvm::utohexstr(*At));
      if (const auto Name = Image.deviceRegisterName(*At, S.Size);
          !Name.empty()) {
        Out->append(" /* ");
        Out->append(Name.str());
        Out->append(" */");
      }
    } else {
      operand(Operands.front(), PrecUnary, Need::Number);
    }
    if (!Read) {
      Out->append(" = ");
      operand(Operands.back(), PrecLowest, Need::Number);
    }
    Out->append(";\n");
    break;
  }
  case StatementKind::Atomic: {
    NameResults();
    indent();
    Assign(S.Size);
    Out->append("__");
    Out->append(llvm::StringRef(ndOpName(S.Opcode)).lower());
    Out->push_back('(');
    const llvm::ArrayRef<Value> Operands = Body->operands(S);
    pointerTo(Operands[0], S.Size ? S.Size : Values.node(Operands[1]).Size,
              S.Space);
    for (Value V : Operands.drop_front()) {
      Out->append(", ");
      operand(V, PrecLowest, Need::Number);
    }
    Out->append(");\n");
    break;
  }
  case StatementKind::Return:
    indent();
    Out->append("return");
    if (Flow->returnsInteger(S)) {
      Out->push_back(' ');
      returnedInteger(Body->operands(S)[0]);
    } else if (Flow->returnsFloat(S)) {
      Out->push_back(' ');
      floatResult(Body->operands(S)[2]);
    }
    Out->append(";\n");
    break;
  case StatementKind::TailCall:
    indent();
    // A jump to a known non-returning function has no result, even
    // where a different path through this caller returns a value.
    if (S.A == NoValue && !S.ThroughSlot && NeverReturns.contains(S.Target)) {
      callExpression(S, /*AsBits=*/false);
      Out->append(jumpNote(S.Target));
      break;
    }
    // A function that returns nothing hands back nothing of where it goes,
    // and the jump still ends the path.
    if (!Flow->returnsNothing()) {
      ReturnsCalled = true;
      Out->append("return ");
    }
    callExpression(S, /*AsBits=*/!Flow->returnsNothing());
    Out->append(jumpNote(S.Target));
    if (Flow->returnsNothing()) {
      indent();
      Out->append("return;\n");
    }
    break;
  case StatementKind::RunsInto:
    indent();
    followingTransfer(S);
    break;
  case StatementKind::Gap: {
    indent();
    const auto &Gap = Function->Gaps.find(S.Address)->second;
    if (Gap.OpaqueFloating) {
      if (Gap.Reason.empty()) {
        Out->append("// Skipped x87/MMX instruction at 0x");
        hex(S.Address);
        Out->append(". ");
      } else {
        Out->append(Gap.Reason);
        Out->append(" // ");
      }
      Out->append("x87/MMX state and memory effects unknown.\n");
    } else {
      Out->append("// Skipped ");
      Out->append(Gap.Reason);
      Out->append(". Written registers are unknown.\n");
    }
    break;
  }
  case StatementKind::Stop:
    indent();
    Out->append("// execution stops here\n");
    break;
  case StatementKind::Branch:
  case StatementKind::ComputedJump:
    // Written where the block ends, after its assignments.
    break;
  }
}

bool FunctionPrinter::blockBody(uint32_t Id, uint32_t Tail) {
  const BlockBody &B = Body->Blocks[Id];
  const llvm::ArrayRef<Statement> Statements = Body->statements(B);
  ++Stamp;
  Stale.clear();
  ResultsUsed.clear();
  Marked.clear();
  // A name is its block's. reference() takes back those of the values it
  // marks, and these it does not mark.
  for (const Value V : NamedAtEnd)
    TempOf[V] = 0;
  NamedAtEnd.clear();
  Pending.clear();
  Assigned.clear();
  releaseHeld();
  HeldStores.clear();
  // A store the text leaves out, into a slot nothing reads, changes no
  // memory that anything reads: what is read under the order after it is
  // what was there under the order before it. Every change of memory is
  // a statement, so the order after one is the next statement's.
  SameOrder.clear();
  for (uint32_t I = 0; I < Statements.size(); ++I)
    if (Flow->storesUnread(B.FirstStatement + I)) {
      const uint32_t After =
          I + 1 < Statements.size() ? Statements[I + 1].Order : B.OrderOut;
      if (After != Statements[I].Order)
        SameOrder.emplace_back(After, sameOrder(Statements[I].Order));
    }

  if (NeedsLabel[Id] == 1) {
    label(Id);
    Out->append(":\n");
  }
  if (Graph->Blocks[Id].ExceptionEntry) {
    indent();
    Out->append("// unwinding enters here\n");
  }

  // What the block leaves in registers that later blocks read. A register
  // given back what it held where the block starts, as after a call that
  // changed it, is in the text the variable it was all along.
  for (const CellValue &Value : Body->outs(B)) {
    if (!Flow->liveOut(Id, Value.Cell))
      continue;
    if (const ValueNode &Held = Values.node(Value.V);
        Held.Kind == ValueKind::Entry && Held.A == Value.Cell && Held.B == Id)
      continue;
    Pending.push_back(
        {Value.Cell, Value.V, 0, Flow->leaves(Value.V), NoStatement, 0});
  }
  {
    // A result register a call of the block left and a later block reads.
    const uint32_t Results[3] = {Registers.IntegerResult,
                                 Registers.IntegerResultHigh,
                                 Registers.FloatResult};
    for (unsigned K = 0; K < 3; ++K) {
      const uint32_t Cell = Results[K];
      if (Cell == UINT32_MAX || B.ResultOf[K] == NoStatement ||
          !Flow->liveOut(Id, Cell))
        continue;
      Pending.push_back({Cell, NoValue, newTemp(), 0, B.ResultOf[K], K});
    }
  }

  // The test the block ends with is written in the line that opens its
  // loop: nothing of it is computed here.
  const bool TestAtTop = testAtTopOf(Id) || GuardsLeftOut[Id] != 0;
  // The call the block's test is written with, if any, or the one its
  // return gives back.
  const uint32_t TestCall = !TestAtTop && !Statements.empty() &&
                                    !Chosen.Tests.empty() &&
                                    Chosen.Tests.front().Block == Id
                                ? callInTest(Id)
                                : callInReturn(Id);
  // Mark what the block's text refers to, and under which memory order.
  for (uint32_t I = 0; I < Statements.size(); ++I) {
    const Statement &S = Statements[I];
    if (TestAtTop && I + 1 == Statements.size())
      break;
    // A call written in the block's test is written, arguments and all,
    // after everything else of the block: where a call may change a slot,
    // its arguments are not read as slots.
    if (B.FirstStatement + I == TestCall && !Held.empty() &&
        takesFrameAddress())
      releaseHeld();
    if (!Saves[B.FirstStatement + I])
      Flow->forEachUse(
          *Body, S, [&](Value V) { reference(V, sameOrder(S.Order)); },
          /*Written=*/true);
    holdAfter(S, B.FirstStatement + I);
  }
  for (const Assignment &A : Pending)
    if (A.V != NoValue)
      reference(A.V, sameOrder(B.OrderOut));
  // The tests joined to this block's own are written in its condition.
  // Each is evaluated only where the tests before it send control on, so
  // nothing of it is computed ahead under a name: it is written in full.
  // The two values a choice gives one register are written in its
  // conditional expression, each in full: only one of them is computed.
  if (Selected.Cell != UINT32_MAX && !Chosen.Tests.empty() &&
      Chosen.Tests.front().Block == Id) {
    reference(Selected.Holds, Body->Blocks[Selected.HoldsIn].OrderOut);
    reference(Selected.Fails, Body->Blocks[Selected.FailsIn].OrderOut);
  }
  // A call one of them reads is written in it too, with its arguments, as
  // is the one the return gives back.
  CallsInTests.clear();
  if (TestCall != NoStatement)
    CallsInTests.push_back(TestCall);
  callsInArguments(Id);
  if (!TestAtTop && !Statements.empty() && !Chosen.Tests.empty() &&
      Chosen.Tests.front().Block == Id) {
    for (const JoinedTest &Test : llvm::drop_begin(Chosen.Tests)) {
      reference(Test.V,
                Body->statements(Body->Blocks[Test.Block]).back().Order);
      const uint32_t Call = callInTest(Test.Block);
      if (Call == NoStatement)
        continue;
      CallsInTests.push_back(Call);
      const Statement &Called = Body->Statements[Call];
      Flow->forEachUse(
          *Body, Called, [&](Value V) { reference(V, Called.Order); },
          /*Written=*/true);
    }
  }

  settleMarked();
  llvm::sort(Stale);

  // References need not visit results in the order of the calls. Group
  // them by producer for a single forward scan, preserving the order in
  // which outputs of the same statement receive their temporary names.
  const auto ByProducer = [](const auto &L, const auto &R) {
    return L.first < R.first;
  };
  if (!std::is_sorted(ResultsUsed.begin(), ResultsUsed.end(), ByProducer))
    llvm::stable_sort(ResultsUsed, ByProducer);
  // A call whose result the next statement stores whole in a slot of the
  // frame, and nothing else reads but from that slot, is the assignment
  // the source wrote: `x = f();`, with no name in between.
  StoredResults.clear();
  for (const uint32_t At : HeldStores) {
    // The stores that gave a slot a value to hold, where the block's text
    // was counted: each is one storesWhole() answers for.
    if (At == B.FirstStatement)
      continue;
    const uint32_t Index = At - 1, I = Index - B.FirstStatement;
    const Statement &Call = Statements[I], &Store = Statements[I + 1];
    if (Call.Kind != StatementKind::Call || Call.NeverReturns || Saves[Index] ||
        llvm::is_contained(CallsInTests, Index))
      continue;
    // What is stored is the call's first result, or its low bytes.
    Value Result = Store.B;
    if (const ValueNode &Low = Values.node(Result);
        Low.Kind == ValueKind::Operation && Low.Opcode == NdOp::SUBBYTES &&
        Values.asConstant(Low.B) == std::optional<uint64_t>(0))
      Result = Low.A;
    const ValueNode &R = Values.node(Result);
    if (R.Kind != ValueKind::Result || R.A != Index || R.B != 0 ||
        Uses[Store.B] != 1 || Uses[Result] != 1)
      continue;
    // No register carries a result of the call out of the block, and the
    // text reads no other result of it.
    if (llvm::any_of(Pending,
                     [&](const Assignment &A) {
                       return A.V == NoValue && A.Statement == Index;
                     }) ||
        llvm::any_of(ResultsUsed, [&](const auto &Used) {
          return Used.first == Index && Used.second != Result;
        }))
      continue;
    StoredResults.push_back(Index);
  }
  HeldStores.clear();
  releaseHeld();
  size_t NextUsedResult = 0, NextStale = 0;
  // How many of the block's statements Held has taken the effect of.
  uint32_t Taken = 0;
  const auto HoldThrough = [&](uint32_t Count) {
    for (; Taken < Count; ++Taken)
      holdAfter(Statements[Taken], B.FirstStatement + Taken);
  };
  for (uint32_t I = 0; I < Statements.size(); ++I) {
    HoldThrough(I);
    const Statement &S = Statements[I];
    if (Saves[B.FirstStatement + I] ||
        (TestAtTop && I + 1 == Statements.size()))
      continue;
    Flow->forEachUse(*Body, S, [&](Value V) { prepare(V); }, /*Written=*/true);
    if (S.ChangesMemory && !Flow->storesUnread(B.FirstStatement + I))
      // Reads of the memory this statement changes, used after it.
      for (; NextStale < Stale.size() &&
             Stale[NextStale].first <= sameOrder(S.Order);
           ++NextStale)
        prepare(Stale[NextStale].second);
    // The fallthrough of a conditional transfer belongs to its untaken
    // arm. Printing it here would jump past the condition itself.
    if (S.Kind == StatementKind::RunsInto && I &&
        Statements[I - 1].Kind == StatementKind::Branch &&
        Survivor[Id] == NoBlock)
      continue;
    // Written in the test that reads it.
    if (llvm::is_contained(CallsInTests, B.FirstStatement + I)) {
      if (!Held.empty() && takesFrameAddress())
        releaseHeld();
      mark(S.Address);
      continue;
    }
    // What the code read between a call and the store of its result, and
    // uses after both, is named once the call is written: after the
    // assignment, where the call is written as one. The store may change
    // none of it: no slot it overlaps, and where the function made a value
    // of an address of its frame, nothing read through a pointer.
    const auto Stored = llvm::find(StoredResults, B.FirstStatement + I);
    if (Stored != StoredResults.end()) {
      const Statement &Store = Statements[I + 1];
      const uint32_t Before = sameOrder(Store.Order);
      const int64_t At = Values.stackOffset(Store.A);
      for (size_t K = NextStale; K < Stale.size() && Stale[K].first <= Before;
           ++K) {
        const Value Read = Stale[K].second;
        const ValueNode &N = Values.node(Read);
        if (TempOf[Read] != 0)
          continue;
        if (N.Aux == 0 && Values.isStack(N.A)
                ? frameSlotsOverlap(At, Store.Size, Values.stackOffset(N.A),
                                    N.Size)
                : takesFrameAddress()) {
          StoredResults.erase(Stored);
          break;
        }
      }
    }
    statement(S, B.FirstStatement + I, NextUsedResult);
    // A call written as the assignment to the slot its result is stored
    // in has stored it: what is written next reads the slot.
    if (llvm::is_contained(StoredResults, B.FirstStatement + I))
      HoldThrough(I + 2);
  }
  HoldThrough(static_cast<uint32_t>(Statements.size()));

  const Statement *End = endOf(Id);
  for (const Assignment &A : Pending)
    if (A.V != NoValue)
      prepare(A.V);

  // The registers assigned here and what the assignments read.
  uint64_t Written = 0;
  bool Unknown = false;
  for (const Assignment &A : Pending) {
    const unsigned Index = Flow->indexOf(A.Cell);
    if (Index < 64)
      Written |= uint64_t(1) << Index;
    else
      Unknown = true;
  }
  // The transfer reads its operand after the assignments: where it reads a
  // register they change, it must mean the value the register had before,
  // unless the operand is exactly what a register now holds.
  // What the transfer reads: a branch's condition, a table's index, or a
  // computed destination.
  const Value EndReads =
      !End || TestAtTop ? NoValue
      : End->Kind == StatementKind::ComputedJump && End->Jump == JumpKind::Table
          ? End->B
          : End->A;
  if (EndReads != NoValue) {
    // A parameter the heading declares narrower than its register names
    // only the low bytes of what it is assigned: the operand reads the
    // value itself.
    for (const Assignment &A : Pending)
      if (A.V != NoValue && TempOf[A.V] == 0 &&
          !(A.Cell < ParameterBytes.size() && ParameterBytes[A.Cell]) &&
          (Values.node(A.V).Kind == ValueKind::Operation ||
           Values.node(A.V).Kind == ValueKind::Load))
        Assigned.try_emplace(A.V, A.Cell + 1);
    uint64_t Reads = 0;
    Work.clear();
    Work.push_back(EndReads);
    while (!Work.empty()) {
      const Value V = Work.back();
      Work.pop_back();
      if (TempOf[V] != 0 || Assigned.count(V))
        continue;
      const ValueNode &N = Values.node(V);
      switch (N.Kind) {
      case ValueKind::Entry:
        Reads |= Flow->leaves(V);
        if (Flow->indexOf(N.A) >= 64)
          Unknown = Unknown || !Pending.empty();
        break;
      case ValueKind::Load:
        Work.push_back(N.A);
        break;
      case ValueKind::Operation:
        Work.push_back(N.A);
        if (N.B != NoValue)
          Work.push_back(N.B);
        if (N.C != NoValue)
          Work.push_back(N.C);
        break;
      case ValueKind::Piece:
        Work.push_back(N.A);
        Work.push_back(N.B);
        break;
      case ValueKind::Result:
        // A call written in the test reads its arguments there.
        if (N.B == 0 && llvm::is_contained(CallsInTests, N.A))
          Flow->forEachUse(
              *Body, Body->Statements[N.A],
              [&](Value Operand) { Work.push_back(Operand); },
              /*Written=*/true);
        break;
      default:
        break;
      }
    }
    if ((Reads & Written) || Unknown) {
      Assigned.clear();
      prepare(EndReads);
      if (TempOf[EndReads] == 0 && !Values.isConstant(EndReads))
        define(EndReads);
    } else {
      prepare(EndReads);
    }
  }

  // The assignments happen together: order them so that none reads a
  // register an earlier one wrote, going through a name where they form a
  // cycle.
  if (Unknown)
    for (Assignment &A : Pending)
      if (A.V != NoValue && TempOf[A.V] == 0 && !Values.isConstant(A.V)) {
        define(A.V);
        A.Reads = 0;
      }
  // The block goes straight on to one that returns the register it was
  // handed: where that register is all this block assigns, the return is
  // written here with the value itself.
  if (Tail != NoBlock && Pending.size() == 1) {
    const Statement &Return = Body->statements(Body->Blocks[Tail]).front();
    const bool Integer = Flow->returnsInteger(Return);
    const uint32_t Returned = Integer ? Registers.IntegerResult
                              : Flow->returnsFloat(Return)
                                  ? Registers.FloatResult
                                  : UINT32_MAX;
    const Assignment &A = Pending.front();
    if (Returned != UINT32_MAX) {
      const Value Operand = Body->operands(Return)[Integer ? 0 : 2];
      const ValueNode &N = Values.node(Operand);
      if ((A.Cell == Returned && N.Kind == ValueKind::Entry && N.A == A.Cell &&
           N.B == Tail) ||
          returnsLiteral(Tail, A.Cell, A.V)) {
        mark(Return.Address);
        indent();
        Out->append("return ");
        if (A.V == NoValue) {
          // What a call left in the register: all of it, but where the
          // function's own result is narrower.
          if (!Integer && !Flow->returnsOnStack()) {
            resultLeft(A);
          } else {
            if (!Integer && A.Cell < CellFloat.size() && CellFloat[A.Cell])
              returned(CellFloat[A.Cell], /*Float=*/true);
            else
              returned(Integer && ResultBytes ? ResultBytes
                                              : Registers.cellBytes(A.Cell));
            carriedTemp(A);
          }
        } else if (!Integer)
          floatResult(A.V);
        else
          returnedInteger(A.V);
        Out->append(";\n");
        UseAssigned = false;
        return true;
      }
    }
  }
  size_t Left = Pending.size();
  std::vector<uint8_t> &Done = DoneScratch;
  Done.assign(Pending.size(), 0);
  while (Left) {
    bool Progress = false;
    for (size_t I = 0; I < Pending.size(); ++I) {
      if (Done[I])
        continue;
      const Assignment &A = Pending[I];
      const unsigned Index = Flow->indexOf(A.Cell);
      const uint64_t Bit = Index < 64 ? uint64_t(1) << Index : 0;
      bool Blocked = false;
      for (size_t J = 0; J < Pending.size() && !Blocked; ++J)
        Blocked = J != I && !Done[J] && (Pending[J].Reads & Bit);
      if (Blocked)
        continue;
      if (Id == Body->BeforeCall.Block && A.Cell == Body->BeforeCall.Cell)
        mark(Body->BeforeCall.Address);
      indent();
      // A write of the register's low bytes over what it held where the
      // block started, which it holds until here, is a write of those
      // bytes: the others stay whatever they were.
      const bool Float = A.Cell < CellFloat.size() && CellFloat[A.Cell];
      Value Low = NoValue, Old = NoValue;
      if (A.V != NoValue && !Float && Values.lowBytesWritten(A.V, Old, Low))
        if (const ValueNode &O = Values.node(Old);
            O.Kind != ValueKind::Entry || O.A != A.Cell || O.B != Id)
          Low = NoValue;
      CellAssigned[A.Cell] = 1;
      if (Low != NoValue) {
        Out->append("*(");
        type(Values.node(Low).Size);
        Out->append(" *)&");
        cellName(A.Cell);
        Out->append(" = ");
        integerAssignment(Low, PrecLowest);
      } else {
        cellName(A.Cell);
        Out->append(" = ");
        // A floating cell is given a floating value as it is.
        if (A.V == NoValue)
          carriedTemp(A);
        else if (Float)
          floatValue(A.V, PrecLowest, CellFloat[A.Cell]);
        else if (llvm::is_contained(PointerRegisters, A.Cell))
          // A register the heading declares a pointer is given one.
          pointerValue(A.V, registerPointee(A.Cell));
        else
          // A pointer copied to an integer register across a block edge
          // carries its address bits, including on the short path of a loop.
          integerAssignment(A.V, PrecLowest);
      }
      Out->append(";\n");
      Done[I] = 1;
      --Left;
      Progress = true;
    }
    if (!Progress) {
      // What is left forms cycles: compute every value that reads a
      // register still to be assigned before assigning any of them.
      uint64_t Targets = 0;
      for (size_t I = 0; I < Pending.size(); ++I)
        if (const unsigned Index = Flow->indexOf(Pending[I].Cell);
            !Done[I] && Index < 64)
          Targets |= uint64_t(1) << Index;
      for (size_t I = 0; I < Pending.size(); ++I) {
        Assignment &A = Pending[I];
        if (Done[I] || !(A.Reads & Targets))
          continue;
        if (A.V != NoValue && TempOf[A.V] == 0)
          define(A.V);
        A.Reads = 0;
      }
    }
  }

  UseAssigned = !Assigned.empty();
  return false;
}

uint32_t FunctionPrinter::onward(uint32_t Id) const {
  const auto &B = Graph->Blocks[Id];
  return Survivor[Id] != NoBlock ? Survivor[Id]
         : B.Taken != NoBlock    ? B.Taken
                                 : B.Next;
}

void FunctionPrinter::findEnds() {
  Ends.assign(Graph->Blocks.size(), nullptr);
  for (uint32_t Id : Graph->Order)
    // A stack protector comparison is left out: the block goes on to where
    // an intact guard leads.
    if (Survivor[Id] == NoBlock)
      Ends[Id] = endStatement(Body->statements(Body->Blocks[Id]));
}

const Statement *
FunctionPrinter::endStatement(llvm::ArrayRef<Statement> Statements) {
  // The branch or computed jump that ends the block; a statement that says
  // the block runs on into the next function may follow it.
  // A symbolic fallthrough keeps the branch as the block terminator.
  if (Statements.size() >= 2 &&
      Statements.back().PrintedCleanup == Statement::Cleanup::Symbolic &&
      Statements[Statements.size() - 2].Kind == StatementKind::Branch)
    return &Statements[Statements.size() - 2];
  for (size_t Back = 1; Back <= 2 && Back <= Statements.size(); ++Back) {
    const Statement &S = Statements[Statements.size() - Back];
    if (S.Kind == StatementKind::Branch ||
        S.Kind == StatementKind::ComputedJump ||
        (S.Kind == StatementKind::Gap && S.hasUnknownSuccessor()))
      return &S;
    if (S.Kind != StatementKind::RunsInto)
      break;
  }
  return nullptr;
}

FunctionPrinter::Shown FunctionPrinter::comparison(Value V, bool Negated,
                                                   unsigned Parent) {
  const ValueNode &N = Values.node(V);
  // Read without a sign, nothing is below zero: what is below one, or at
  // most zero, is zero, and what is above zero, or at least one, is not.
  if (N.Opcode == NdOp::INT_LESS || N.Opcode == NdOp::INT_LESSEQUAL) {
    const bool Below = N.Opcode == NdOp::INT_LESS;
    const std::optional<uint64_t> Left = Values.asConstant(N.A);
    const std::optional<uint64_t> Right = Values.asConstant(N.B);
    Value Tested = NoValue;
    bool Zero = false;
    if (!Left && Right && *Right == (Below ? 1u : 0u)) {
      Tested = N.A;
      Zero = true;
    } else if (Left && !Right && *Left == (Below ? 0u : 1u)) {
      Tested = N.B;
    }
    if (Tested != NoValue) {
      const bool Wrapped = PrecEquality < Parent;
      if (Wrapped)
        Out->push_back('(');
      operand(Tested, PrecEquality, Need::Number);
      Out->append(Zero != Negated ? " == 0" : " != 0");
      if (Wrapped)
        Out->push_back(')');
      return typed(1, Wrapped ? PrecPrimary : PrecEquality);
    }
  }
  // Written with a constant on the right, and negated by its opposite.
  // Two values read from variables or memory stand in the order the code
  // read them, the comparison written with the opposite sign where that
  // is the second before the first.
  const bool Signed =
      N.Opcode == NdOp::INT_SLESS || N.Opcode == NdOp::INT_SLESSEQUAL;
  const bool Equality =
      N.Opcode == NdOp::INT_EQUAL || N.Opcode == NdOp::INT_NOTEQUAL;
  const bool Flip =
      Values.isConstant(N.A) ? !Values.isConstant(N.B) : readBefore(N.B, N.A);
  const Value L = Flip ? N.B : N.A, R = Flip ? N.A : N.B;
  const char *Operator = "";
  unsigned Prec = PrecRelational;
  switch (N.Opcode) {
  case NdOp::INT_EQUAL:
    Operator = Negated ? " != " : " == ";
    Prec = PrecEquality;
    break;
  case NdOp::INT_NOTEQUAL:
    Operator = Negated ? " == " : " != ";
    Prec = PrecEquality;
    break;
  case NdOp::INT_LESS:
  case NdOp::INT_SLESS:
    // a < b; flipped b > a; negated a >= b; both b <= a.
    Operator = Negated ? (Flip ? " <= " : " >= ") : (Flip ? " > " : " < ");
    break;
  default:
    // a <= b; flipped b >= a; negated a > b; both b < a.
    Operator = Negated ? (Flip ? " < " : " > ") : (Flip ? " >= " : " <= ");
    break;
  }
  const bool Wrapped = Prec < Parent;
  if (Wrapped)
    Out->push_back('(');
  const unsigned Size = Values.node(L).Size;
  if (Signed) {
    operand(L, Prec, Need::Signed);
    Out->append(Operator);
    operand(R, Prec + 1, Need::Signed);
  } else {
    const size_t AtL = Out->size();
    Shown TL = operand(L, Prec, Need::Number);
    const size_t EndL = Out->size();
    Out->append(Operator);
    const size_t AtR = Out->size();
    Shown TR = operand(R, Prec + 1, Need::Number);
    // C compares in the wider of the two types, as signed numbers when
    // that type is signed. Two unsigned readings compare right in any; so
    // do two signed ones, for equality. Otherwise the comparison has to
    // be in the unsigned type of the value's own width, which C widens
    // every reading to rightly.
    const bool LeftZero = TL.Ext == Extension::Zero;
    const bool RightZero = TR.Ext == Extension::Zero;
    const Shown T = usual(TL, TR);
    bool Right = LeftZero && RightZero;
    if (!Right && T.Bytes == Size)
      Right = Equality || !T.Signed;
    if (!Right && Equality && !LeftZero && !RightZero)
      Right = true;
    if (!Right) {
      if (Size >= 4) {
        if (LeftZero && !TL.Literal && TL.Bytes == Size && !TL.Signed)
          TR = cast(AtR, Out->size(), Size, false, TR);
        else if (TL.Literal)
          TR = cast(AtR, Out->size(), Size, false, TR);
        else
          TL = cast(AtL, EndL, Size, false, TL);
      } else {
        // Narrower than int: each as its unsigned reading.
        if (!RightZero)
          TR = cast(AtR, Out->size(), Size, false, TR);
        if (!LeftZero)
          TL = cast(AtL, EndL, Size, false, TL);
      }
    }
  }
  if (Wrapped)
    Out->push_back(')');
  // C's comparisons are ints, zero or one.
  Shown T = typed(1, Wrapped ? PrecPrimary : Prec);
  return T;
}

void FunctionPrinter::condition(Value V, bool Negated, unsigned Parent) {
  if (!Negated) {
    operand(V, Parent, Need::Number);
    return;
  }
  const ValueNode &N = Values.node(V);
  const bool Named = TempOf[V] != 0 || (UseAssigned && Assigned.count(V) != 0);
  if (!Named && N.Kind == ValueKind::Operation) {
    switch (N.Opcode) {
    case NdOp::INT_EQUAL:
    case NdOp::INT_NOTEQUAL:
    case NdOp::INT_LESS:
    case NdOp::INT_LESSEQUAL:
    case NdOp::INT_SLESS:
    case NdOp::INT_SLESSEQUAL:
      comparison(V, /*Negated=*/true, Parent);
      return;
    case NdOp::BOOL_NOT:
      operand(N.A, Parent, Need::Number);
      return;
    case NdOp::BOOL_AND:
    case NdOp::BOOL_OR: {
      // Not both is either not; not either is neither.
      const bool And = N.Opcode == NdOp::BOOL_AND;
      const unsigned Prec = And ? PrecOr : PrecAnd;
      if (Prec < Parent)
        Out->push_back('(');
      condition(N.A, true, Prec);
      Out->append(And ? " || " : " && ");
      condition(N.B, true, Prec + 1);
      if (Prec < Parent)
        Out->push_back(')');
      return;
    }
    default:
      break;
    }
  }
  Out->push_back('!');
  operand(V, PrecUnary, Need::Number);
}

FunctionPrinter::Arm FunctionPrinter::armOf(uint32_t From, uint32_t To,
                                            uint32_t Next) const {
  if (To == NoBlock)
    return Arm::Leaves;
  if (To == Next)
    return unwrittenResult(From, To) ? Arm::Copy : Arm::Falls;
  for (size_t I = Around.size(); I-- > 0;)
    if (Around[I].IsLoop) {
      if (To == Around[I].Head)
        return Arm::Continue;
      break;
    }
  if (!Around.empty()) {
    // Where a `break` goes, and where control goes on from there through
    // blocks that write nothing: a way that arrives at any of them, itself
    // only passing such blocks, leaves as the `break` does. A return each
    // path sets a value for stays with its path, as it does where paths
    // join.
    llvm::SmallVector<uint32_t, 4> Exits;
    for (uint32_t Exit = Around.back().Exit;
         Exit != NoBlock && Exits.size() < limits::kMaxPassedBlocks;
         Exit = Forward[Exit])
      Exits.push_back(Exit);
    uint32_t Before = From;
    for (uint32_t At = To, Step = 0;
         At != NoBlock && Step < limits::kMaxPassedBlocks;
         Before = At, At = Forward[At], ++Step) {
      if (!llvm::is_contained(Exits, At))
        continue;
      if (At == To)
        return Arm::Break;
      const uint32_t Tail = returnAt(At);
      if (Tail == NoBlock ||
          !(returnsWhatEachPathSet(Tail) || unwrittenResult(Before, At)))
        return Arm::Break;
      break;
    }
  }
  if (!Emitted[To] && Level < limits::kMaxNesting &&
      (To == JoinArm ||
       (!Structure->Placed[To] && Structure->OnlyFrom[To] == From)))
    return Arm::Inline;
  if (returnAt(To) != NoBlock)
    return Arm::Copy;
  return Arm::Goto;
}

uint32_t FunctionPrinter::returnAt(uint32_t Id) const {
  // Through the blocks that write nothing, as far as a block that only
  // returns.
  for (unsigned Step = 0; Step < limits::kMaxReturnChain; ++Step) {
    if (onlyReturns(Id))
      return Id;
    Id = Forward[Id];
    if (Id == NoBlock)
      break;
  }
  return NoBlock;
}

bool FunctionPrinter::onlyReturns(uint32_t Id) const {
  const Block &G = Graph->Blocks[Id];
  if (G.Taken != NoBlock || G.Next != NoBlock || G.CaseCount != 0 ||
      G.ExceptionEntry || Structure->HeadsLoop[Id])
    return false;
  const llvm::ArrayRef<Statement> Statements =
      Body->statements(Body->Blocks[Id]);
  return Statements.size() == 1 &&
         Statements.front().Kind == StatementKind::Return;
}

bool FunctionPrinter::writtenReturn(uint32_t Id) const {
  // Inside a loop or a `switch` the same code is a `break;` out of what
  // the function ends with.
  if (!Around.empty() || Id == NoBlock || Forward[Id] == NoBlock ||
      Body->Blocks[Id].StatementCount != 0 ||
      !Body->outs(Body->Blocks[Id]).empty() || !onlyReturns(Forward[Id]))
    return false;
  const Statement &Return = Body->statements(Body->Blocks[Forward[Id]]).front();
  if (Flow->returnsInteger(Return) || Flow->returnsFloat(Return))
    return false;
  // Every way to it is one way of a test, and a jump: either the test
  // jumps to it, or it jumps on itself. A block a test only runs on into,
  // and that runs on into the function's end, is no statement at all: the
  // end of an `if` that the function ends with. Nor is the test in a loop:
  // the way out of a loop the function ends with is as much a `break;`.
  const bool Jumps = Graph->Blocks[Id].Taken != NoBlock;
  return llvm::all_of(Graph->preds(Graph->Blocks[Id]), [&](uint32_t From) {
    const Block &Asks = Graph->Blocks[From];
    return Asks.CaseCount == 0 && Asks.Taken != NoBlock &&
           Asks.Next != NoBlock && Asks.Taken != Asks.Next &&
           (Jumps || Asks.Taken == Id) && Structure->Loop[From] == NoBlock;
  });
}

bool FunctionPrinter::unwrittenResult(uint32_t From, uint32_t To) const {
  const uint32_t Cell = Registers.IntegerResult;
  if (!Registers.DedicatedIntegerResult || Flow->writtenBefore(From, Cell))
    return false;
  const uint32_t Tail = returnAt(To);
  if (Tail == NoBlock)
    return false;
  // The return itself may compute the result. Only a read of the cell
  // exactly as this edge supplies it can be left out. Unwinding can
  // supply a value too, even where no instruction wrote one.
  const Statement &Return = Body->statements(Body->Blocks[Tail]).front();
  if (!Flow->returnsInteger(Return) ||
      (Registers.FloatResult != UINT32_MAX &&
       Flow->writtenBefore(Tail, Registers.FloatResult)) ||
      (!Function->ExceptionEntries.empty() &&
       !Graph->dominates(Graph->Entry, From)))
    return false;
  const ValueNode &N = Values.node(Body->operands(Return)[0]);
  return N.Kind == ValueKind::Entry && N.A == Cell && N.B == Tail;
}

bool FunctionPrinter::returnsLiteral(uint32_t Tail, uint32_t Cell,
                                     Value V) const {
  auto Bits = Values.asConstant(V);
  if (!Bits || Values.node(V).Aux != ValueGraph::NotAddress ||
      (ResultBytes && !llvm::isUIntN(ResultBytes * 8, *Bits)))
    return false;
  const Statement &Return = Body->statements(Body->Blocks[Tail]).front();
  if (!Flow->returnsInteger(Return))
    return false;
  const Value Base = simpleReturnBase(Body->operands(Return)[0], Bits);
  if (Base == NoValue)
    return false;
  const auto &N = Values.node(Base);
  return N.Kind == ValueKind::Entry && N.A == Cell && N.B == Tail;
}

bool FunctionPrinter::returnsWhatEachPathSet(uint32_t Tail) const {
  const Statement &Return = Body->statements(Body->Blocks[Tail]).front();
  const bool Integer = Flow->returnsInteger(Return);
  if (!Integer && !Flow->returnsFloat(Return))
    return false;
  const uint32_t Returned =
      Integer ? Registers.IntegerResult : Registers.FloatResult;
  const ValueNode &Operand =
      Values.node(Body->operands(Return)[Integer ? 0 : 2]);
  return Operand.Kind == ValueKind::Entry && Operand.A == Returned &&
         Operand.B == Tail;
}

void FunctionPrinter::copy(uint32_t From, uint32_t Id) {
  if (unwrittenResult(From, Id)) {
    mark(Body->statements(Body->Blocks[Id]).front().Address);
    indent();
    Out->append("return;\n");
    return;
  }
  const uint8_t Label = NeedsLabel[Id];
  NeedsLabel[Id] = 0;
  blockBody(Id);
  NeedsLabel[Id] = Label;
}

void FunctionPrinter::passTo(Arm Kind, uint32_t From, uint32_t To) {
  if ((Kind != Arm::Break && Kind != Arm::Continue) || Around.empty())
    return;
  // Where the statement goes: the loop's head, or where its `break` goes
  // and where control goes on from there through blocks that write nothing.
  llvm::SmallVector<uint32_t, 4> Goals;
  if (Kind == Arm::Continue) {
    for (size_t I = Around.size(); I-- > 0;)
      if (Around[I].IsLoop) {
        Goals.push_back(Around[I].Head);
        break;
      }
  } else {
    for (uint32_t Exit = Around.back().Exit;
         Exit != NoBlock && Goals.size() < limits::kMaxPassedBlocks;
         Exit = Forward[Exit])
      Goals.push_back(Exit);
  }
  // The blocks passed on the way that nothing else leads to are written
  // by the statement.
  for (unsigned Step = 0; To != NoBlock && Step < limits::kMaxPassedBlocks &&
                          !llvm::is_contained(Goals, To);
       From = To, To = Forward[To], ++Step) {
    if (Structure->OnlyFrom[To] != From || Structure->Placed[To])
      break;
    Emitted[To] = 1;
  }
}

void FunctionPrinter::jump(Arm Kind, uint32_t To, const Statement *End) {
  switch (Kind) {
  case Arm::Continue:
    if (!Dry)
      Out->append("continue;");
    break;
  case Arm::Break:
    Around.back().BreakUsed = true;
    if (!Dry)
      Out->append("break;");
    break;
  case Arm::Goto:
    NeedsLabel[To] = 1;
    if (!Dry) {
      Out->append("goto ");
      label(To);
      Out->push_back(';');
    }
    break;
  case Arm::Leaves:
    if (!Dry) {
      // The jump goes to another function.
      Out->append("goto ");
      if (const auto *Known = End ? Names.functionAt(End->Target) : nullptr) {
        Out->append(*Known);
      } else {
        Out->append("sub_");
        hex(End ? End->Target : 0);
      }
      if (End && !Function->MissingStackInputs.empty() &&
          Function->MissingStackInputs.contains(End->Address))
        Out->append("; // x87 argument unavailable on jump");
      else
        Out->append("; // another function");
    }
    break;
  default:
    break;
  }
}

bool FunctionPrinter::arm(Arm Kind, uint32_t From, uint32_t To, uint32_t Next) {
  if (Kind == Arm::Falls)
    return true;
  if (Kind == Arm::Inline)
    return tree(To, Next);
  if (Kind == Arm::Copy) {
    if (!Dry)
      copy(From, returnAt(To));
    return false;
  }
  if (!Dry)
    indent();
  passTo(Kind, From, To);
  jump(Kind, To, Kind == Arm::Leaves ? endOf(From) : nullptr);
  if (!Dry)
    Out->push_back('\n');
  return false;
}

const Statement *FunctionPrinter::onlyTests(uint32_t Id, uint32_t From) const {
  if (Id == NoBlock || Emitted[Id] || Omitted[Id] || Dead[Id] ||
      Structure->Placed[Id] || Structure->OnlyFrom[Id] != From ||
      Structure->HeadsLoop[Id] || !Structure->after(Id).empty() ||
      Survivor[Id] != NoBlock)
    return nullptr;
  // A test the opening line of a loop stands for is no part of the test
  // before it: it goes unwritten.
  if (GuardsLeftOut[Id])
    return nullptr;
  const Block &G = Graph->Blocks[Id];
  // A test that decides whether its loop goes round again is the loop's
  // own condition, as the `while` of a `do` is, not a part of the test
  // before it that leaves the loop. Where the loop holds nothing but
  // tests, from its head to this one, they are one condition:
  // `while (a && b);`.
  const uint32_t First = Chosen.Tests.front().Block;
  for (uint32_t To : {G.Taken, G.Next})
    if (To != NoBlock && Structure->HeadsLoop[To] &&
        Structure->inLoop(Id, To) && !(To == First && testOf(First)))
      return nullptr;
  return testOf(Id);
}

const Statement *FunctionPrinter::testOf(uint32_t Id) const {
  const Block &G = Graph->Blocks[Id];
  if (G.Taken == NoBlock || G.Next == NoBlock || G.Taken == G.Next ||
      G.CaseCount != 0 || G.ExceptionEntry)
    return nullptr;
  const BlockBody &B = Body->Blocks[Id];
  const llvm::ArrayRef<Statement> Statements = Body->statements(B);
  // The test alone, or the call it reads and the test: `a && f(b)`.
  const uint32_t Call = Statements.size() == 2 ? callInTest(Id) : NoStatement;
  if (Statements.empty() || Statements.size() > 2 ||
      (Statements.size() == 2 && Call == NoStatement) ||
      Statements.back().Kind != StatementKind::Branch)
    return nullptr;
  // What it leaves in a register for a later block is text of its own.
  for (const CellValue &Left : Body->outs(B)) {
    if (!Flow->liveOut(Id, Left.Cell))
      continue;
    const ValueNode &Held = Values.node(Left.V);
    if (Held.Kind != ValueKind::Entry || Held.A != Left.Cell || Held.B != Id)
      return nullptr;
  }
  for (uint32_t Left : B.ResultOf)
    if (Left != NoStatement && Left != Call)
      return nullptr;
  return &Statements.back();
}

void FunctionPrinter::callsInArguments(uint32_t Id) {
  const BlockBody &B = Body->Blocks[Id];
  const llvm::ArrayRef<Statement> Statements = Body->statements(B);
  if (Registers.IntegerResult == UINT32_MAX)
    return;
  const uint32_t Cells[3] = {Registers.IntegerResult,
                             Registers.IntegerResultHigh,
                             Registers.FloatResult};
  for (uint32_t I = 0; I + 1 < Statements.size(); ++I) {
    const Statement &Inner = Statements[I];
    const Statement &Outer = Statements[I + 1];
    const auto Index = static_cast<uint32_t>(B.FirstStatement + I);
    // A call the text says something of keeps its line, as one the tests
    // or the return already write does.
    if (Inner.Kind != StatementKind::Call ||
        Outer.Kind != StatementKind::Call || Inner.NeverReturns ||
        Inner.PrintedCleanup != Statement::Cleanup::Known || Saves[Index] ||
        Saves[Index + 1] ||
        Inner.Size > Registers.cellBytes(Registers.IntegerResult) ||
        llvm::is_contained(CallsInTests, Index))
      continue;
    // What the call left is no later block's to read.
    bool Left = false;
    for (unsigned K = 0; K < 3; ++K)
      Left |= B.ResultOf[K] == Index && Cells[K] != UINT32_MAX &&
              Flow->liveOut(Id, Cells[K]);
    if (Left)
      continue;
    // The call after it is passed its integer result, whole, once; nothing
    // else reads any of its results. The other arguments read no memory it
    // may write: none at all, or only slots of a frame whose address
    // nothing is given, unless it writes no memory a caller can read.
    const CalleeFacts *Known =
        Flow->facts() ? Flow->facts()->find(Inner.Target, Inner.ThroughSlot)
                      : nullptr;
    const bool WritesNothing =
        Inner.A == NoValue && Known && Known->WritesNoMemory;
    unsigned Passed = 0;
    Value Result = NoValue;
    bool Refused = false;
    Flow->forEachUse(
        *Body, Outer,
        [&](Value Argument) {
          if (Refused)
            return;
          // The result itself, or its low bytes, or either widened: the
          // argument is written as the call, cast as its value is.
          {
            Value Passing = Argument;
            bool Once = true;
            for (unsigned Step = 0; Step < 3; ++Step) {
              const ValueNode &A = Values.node(Passing);
              if (A.Kind == ValueKind::Result && A.A == Index && A.B == 0) {
                if (Once && Uses[Passing] == 1) {
                  ++Passed;
                  Result = Passing;
                } else {
                  Refused = true;
                }
                return;
              }
              if (A.Kind != ValueKind::Operation ||
                  !(A.Opcode == NdOp::INT_ZEXT || A.Opcode == NdOp::INT_SEXT ||
                    (A.Opcode == NdOp::SUBBYTES &&
                     Values.asConstant(A.B) == std::optional<uint64_t>(0))))
                break;
              // What wraps the result is written once too.
              Once &= Uses[Passing] == 1;
              Passing = A.A;
            }
          }
          llvm::SmallVector<Value, 8> Pending{Argument};
          for (unsigned Seen = 0; !Pending.empty() && !Refused; ++Seen) {
            const Value V = Pending.pop_back_val();
            const ValueNode &N = Values.node(V);
            if (Seen > limits::kMaxCallTestNodes ||
                (N.Kind == ValueKind::Result && N.A == Index)) {
              Refused = true;
            } else if (N.Kind == ValueKind::Load) {
              Refused = !WritesNothing && (N.Aux != 0 || !Values.isStack(N.A) ||
                                           takesFrameAddress());
              Pending.push_back(N.A);
            } else if (N.Kind == ValueKind::Operation ||
                       N.Kind == ValueKind::Piece) {
              Pending.push_back(N.A);
              if (N.B != NoValue)
                Pending.push_back(N.B);
              if (N.Kind == ValueKind::Operation && N.C != NoValue)
                Pending.push_back(N.C);
            }
          }
        },
        /*Written=*/true);
    // Nor does anything else of the block read it.
    if (Refused || Passed != 1 || Result == NoValue)
      continue;
    CallsInTests.push_back(Index);
  }
}

uint32_t FunctionPrinter::callInReturn(uint32_t Id) const {
  const BlockBody &B = Body->Blocks[Id];
  const llvm::ArrayRef<Statement> Statements = Body->statements(B);
  if (Statements.size() < 2 ||
      Statements.back().Kind != StatementKind::Return ||
      !Flow->returnsInteger(Statements.back()))
    return NoStatement;
  const auto Index =
      static_cast<uint32_t>(B.FirstStatement + Statements.size() - 2);
  const Statement &Call = Statements[Statements.size() - 2];
  // A call the text says something of keeps its line.
  if (Call.Kind != StatementKind::Call || Call.NeverReturns ||
      Call.PrintedCleanup != Statement::Cleanup::Known || Saves[Index] ||
      Registers.IntegerResult == UINT32_MAX ||
      Call.Size > Registers.cellBytes(Registers.IntegerResult))
    return NoStatement;
  // The value returned reads the call's integer result once, and besides
  // it only numbers and what the function holds in registers: no memory,
  // which the call may have changed, unless through the result itself.
  unsigned Count = 0, Seen = 0;
  llvm::SmallVector<Value, 8> Pending{Body->operands(Statements.back())[0]};
  while (!Pending.empty()) {
    const Value V = Pending.pop_back_val();
    const ValueNode &N = Values.node(V);
    if (++Seen > limits::kMaxCallTestNodes)
      return NoStatement;
    switch (N.Kind) {
    case ValueKind::Constant:
    case ValueKind::Stack:
    case ValueKind::Entry:
      break;
    case ValueKind::Result:
      if (N.A != Index || N.B != 0)
        return NoStatement;
      ++Count;
      break;
    case ValueKind::Operation:
      Pending.push_back(N.A);
      if (N.B != NoValue)
        Pending.push_back(N.B);
      if (N.C != NoValue)
        Pending.push_back(N.C);
      break;
    case ValueKind::Load: {
      // What is read through the result is read after the call.
      const ValueNode &At = Values.node(N.A);
      const bool Through =
          (At.Kind == ValueKind::Result && At.A == Index && At.B == 0) ||
          (At.Kind == ValueKind::Operation && At.Opcode == NdOp::INT_ADD &&
           At.B != NoValue && Values.isConstant(At.B) &&
           Values.node(At.A).Kind == ValueKind::Result &&
           Values.node(At.A).A == Index && Values.node(At.A).B == 0);
      if (!Through)
        return NoStatement;
      Pending.push_back(N.A);
      break;
    }
    default:
      return NoStatement;
    }
  }
  return Count == 1 ? Index : NoStatement;
}

uint32_t FunctionPrinter::callInTest(uint32_t Id) const {
  const BlockBody &B = Body->Blocks[Id];
  const llvm::ArrayRef<Statement> Statements = Body->statements(B);
  if (Statements.size() < 2 || Statements.back().Kind != StatementKind::Branch)
    return NoStatement;
  const Statement &Call = Statements[Statements.size() - 2];
  const auto Index =
      static_cast<uint32_t>(B.FirstStatement + Statements.size() - 2);
  // A call the text says something of keeps its line.
  if (Call.Kind != StatementKind::Call || Call.NeverReturns ||
      Call.PrintedCleanup != Statement::Cleanup::Known ||
      Registers.IntegerResult == UINT32_MAX ||
      Call.Size > Registers.cellBytes(Registers.IntegerResult))
    return NoStatement;
  // What the call left is no later block's to read.
  const uint32_t Cells[3] = {Registers.IntegerResult,
                             Registers.IntegerResultHigh,
                             Registers.FloatResult};
  for (unsigned K = 0; K < 3; ++K)
    if (B.ResultOf[K] == Index && Cells[K] != UINT32_MAX &&
        Flow->liveOut(Id, Cells[K]))
      return NoStatement;
  // How often \p Root reads the call's integer result, among constants
  // only; more than once for anything else.
  const auto Reads = [&](Value Root) {
    unsigned Count = 0, Seen = 0;
    llvm::SmallVector<Value, 8> Pending{Root};
    while (!Pending.empty()) {
      const ValueNode &N = Values.node(Pending.pop_back_val());
      if (++Seen > limits::kMaxCallTestNodes)
        return 2u;
      switch (N.Kind) {
      case ValueKind::Constant:
        break;
      case ValueKind::Result:
        if (N.A != Index || N.B != 0)
          return 2u;
        ++Count;
        break;
      case ValueKind::Operation:
        Pending.push_back(N.A);
        if (N.B != NoValue)
          Pending.push_back(N.B);
        if (N.C != NoValue)
          Pending.push_back(N.C);
        break;
      case ValueKind::Load:
        // What is read through the result is read after the call, as the
        // test of `*__errno_location()` is.
        Pending.push_back(N.A);
        break;
      default:
        return 2u;
      }
    }
    return Count;
  };
  if (Statements.back().A == NoValue || Reads(Statements.back().A) != 1)
    return NoStatement;
  // Nor does a register a later block reads hold anything made of it.
  for (const CellValue &Left : Body->outs(B)) {
    if (!Flow->liveOut(Id, Left.Cell))
      continue;
    llvm::SmallVector<Value, 8> Pending{Left.V};
    for (unsigned Seen = 0; !Pending.empty(); ++Seen) {
      const ValueNode &N = Values.node(Pending.pop_back_val());
      if (Seen > limits::kMaxCallTestNodes ||
          (N.Kind == ValueKind::Result && N.A == Index))
        return NoStatement;
      if (N.Kind == ValueKind::Load) {
        Pending.push_back(N.A);
      } else if (N.Kind == ValueKind::Operation || N.Kind == ValueKind::Piece) {
        Pending.push_back(N.A);
        if (N.B != NoValue)
          Pending.push_back(N.B);
        if (N.Kind == ValueKind::Operation && N.C != NoValue)
          Pending.push_back(N.C);
      }
    }
  }
  return Index;
}

bool FunctionPrinter::onlyAssigns(uint32_t Id, uint32_t From, uint32_t &Cell,
                                  Value &V, uint32_t &Onward) const {
  if (Id == NoBlock || Emitted[Id] || Omitted[Id] || Dead[Id] ||
      (Id != JoinArm &&
       (Structure->Placed[Id] || Structure->OnlyFrom[Id] != From)) ||
      Structure->HeadsLoop[Id] || !Structure->after(Id).empty() ||
      Survivor[Id] != NoBlock || NeedsLabel[Id])
    return false;
  const Block &G = Graph->Blocks[Id];
  const BlockBody &B = Body->Blocks[Id];
  if (B.StatementCount != 0 || G.CaseCount != 0 || G.ExceptionEntry ||
      (G.Taken != NoBlock) == (G.Next != NoBlock))
    return false;
  for (uint32_t Left : B.ResultOf)
    if (Left != NoStatement)
      return false;
  Cell = UINT32_MAX;
  for (const CellValue &Out : Body->outs(B)) {
    if (!Flow->liveOut(Id, Out.Cell))
      continue;
    const ValueNode &Held = Values.node(Out.V);
    if (Held.Kind == ValueKind::Entry && Held.A == Out.Cell && Held.B == Id)
      continue;
    // One register, whole, and no floating one.
    if (Cell != UINT32_MAX || Held.Size != Registers.cellBytes(Out.Cell) ||
        (Out.Cell < CellFloat.size() && CellFloat[Out.Cell]) ||
        (Out.V < FloatOf.size() && FloatOf[Out.V]))
      return false;
    Cell = Out.Cell;
    V = Out.V;
  }
  Onward = G.Taken != NoBlock ? G.Taken : G.Next;
  return Cell != UINT32_MAX;
}

void FunctionPrinter::select(uint32_t Next) {
  Selected = {};
  if (Chosen.Tests.empty() || Next == NoBlock || Chosen.Taken == NoBlock ||
      Chosen.Else == NoBlock || Chosen.Taken == Chosen.Else ||
      Level >= limits::kMaxNesting)
    return;
  uint32_t HoldsCell = 0, FailsCell = 0, HoldsOn = NoBlock, FailsOn = NoBlock;
  Value Holds = NoValue, Fails = NoValue;
  if (!onlyAssigns(Chosen.Taken, Chosen.TakenFrom, HoldsCell, Holds, HoldsOn) ||
      !onlyAssigns(Chosen.Else, Chosen.ElseFrom, FailsCell, Fails, FailsOn) ||
      HoldsCell != FailsCell || HoldsOn != Next || FailsOn != Next)
    return;
  // A return of what each path set stays each path's own return.
  if (const uint32_t Tail = returnAt(Next);
      Tail != NoBlock &&
      ((HoldsCell == Registers.IntegerResult && returnsWhatEachPathSet(Tail)) ||
       returnsLiteral(Tail, HoldsCell, Holds) ||
       returnsLiteral(Tail, FailsCell, Fails)))
    return;
  Selected = {HoldsCell, Holds, Fails, Chosen.Taken, Chosen.Else};
}

void FunctionPrinter::choose(uint32_t X, const Statement &End) {
  const Block &G = Graph->Blocks[X];
  Chosen.Tests.clear();
  Chosen.Tests.push_back({X, End.A, false, false});
  Chosen.Taken = G.Taken;
  Chosen.TakenFrom = X;
  Chosen.Else = G.Next;
  Chosen.ElseFrom = X;
  while (Chosen.Tests.size() < limits::kMaxJoinedTests &&
         Chosen.Taken != NoBlock && Chosen.Else != NoBlock &&
         Chosen.Taken != Chosen.Else) {
    // Reached where the condition so far fails: it holds after all where
    // this test sends control to where it already led.
    if (const Statement *Test = onlyTests(Chosen.Else, Chosen.ElseFrom)) {
      const uint32_t Y = Chosen.Else;
      const Block &B = Graph->Blocks[Y];
      if (B.Taken == Chosen.Taken || B.Next == Chosen.Taken) {
        const bool Negated = B.Taken != Chosen.Taken;
        Chosen.Tests.push_back({Y, Test->A, Negated, /*And=*/false});
        Chosen.Else = Negated ? B.Taken : B.Next;
        Chosen.ElseFrom = Y;
        continue;
      }
    }
    // Reached where the condition so far holds: it fails after all where
    // this test sends control to where its failing already led.
    if (const Statement *Test = onlyTests(Chosen.Taken, Chosen.TakenFrom)) {
      const uint32_t Y = Chosen.Taken;
      const Block &B = Graph->Blocks[Y];
      if (B.Next == Chosen.Else || B.Taken == Chosen.Else) {
        const bool Negated = B.Next != Chosen.Else;
        Chosen.Tests.push_back({Y, Test->A, Negated, /*And=*/true});
        Chosen.Taken = Negated ? B.Next : B.Taken;
        Chosen.TakenFrom = Y;
        continue;
      }
    }
    break;
  }
}

void FunctionPrinter::tests(const Choice &Whole, size_t Count, bool Negated,
                            unsigned Parent) {
  const JoinedTest &Last = Whole.Tests[Count - 1];
  if (Count == 1) {
    condition(Last.V, Last.Negated != Negated, Parent);
    return;
  }
  // Not both is either not; not either is neither.
  const bool And = Last.And != Negated;
  const unsigned Prec = And ? PrecAnd : PrecOr;
  if (Prec < Parent)
    Out->push_back('(');
  tests(Whole, Count - 1, Negated, Prec);
  Out->append(And ? " && " : " || ");
  condition(Last.V, Last.Negated != Negated, Prec + 1);
  if (Prec < Parent)
    Out->push_back(')');
}

bool FunctionPrinter::branch(uint32_t X, const Statement &End, uint32_t Next) {
  // The arms written below end in choices of their own.
  const Choice Whole = Chosen;
  for (const JoinedTest &Test : llvm::drop_begin(Whole.Tests))
    Emitted[Test.Block] = 1;
  // A test written as a choice of two values is written: no loop's
  // opening line stands for it.
  if (Dry && Selected.Cell != UINT32_MAX && GuardsLeftOut[X])
    refuseTop(GuardsLeftOut[X] - 1);
  // One of two values for one register, both ways going on to what is
  // written next: `r = c ? a : b;`.
  if (Selected.Cell != UINT32_MAX) {
    const Selection Both = Selected;
    Selected = {};
    Emitted[Both.HoldsIn] = Emitted[Both.FailsIn] = 1;
    if (!Dry) {
      mark(End.Address);
      for (const JoinedTest &Test : llvm::drop_begin(Whole.Tests))
        for (const Statement &Joined :
             Body->statements(Body->Blocks[Test.Block]))
          mark(Joined.Address);
      indent();
      CellAssigned[Both.Cell] = 1;
      cellName(Both.Cell);
      Out->append(" = ");
      // One and zero are what the condition itself is worth.
      const std::optional<uint64_t> One = Values.asConstant(Both.Holds);
      const std::optional<uint64_t> Zero = Values.asConstant(Both.Fails);
      if (One && Zero && *One + *Zero == 1) {
        tests(Whole, Whole.Tests.size(), /*Negated=*/*One == 0, PrecLowest);
      } else {
        tests(Whole, Whole.Tests.size(), /*Negated=*/false, PrecTernary + 1);
        Out->append(" ? ");
        integerAssignment(Both.Holds, PrecTernary + 1);
        Out->append(" : ");
        integerAssignment(Both.Fails, PrecTernary);
      }
      Out->append(";\n");
      UseAssigned = false;
      Assigned.clear();
    }
    return true;
  }
  Arm Then = armOf(Whole.TakenFrom, Whole.Taken, Next);
  // A fallthrough into another function has no local successor.
  Arm Else = Whole.Else == NoBlock ? Arm::None
                                   : armOf(Whole.ElseFrom, Whole.Else, Next);
  // The arms written below have conditions of their own.
  JoinArm = NoBlock;
  // A way that only passes blocks that write nothing, which nothing else
  // leads to, on to where the choice goes on is no arm: control runs off
  // the end of what is written, and the blocks passed are written by this.
  const auto Passes = [&](uint32_t From, uint32_t To) {
    for (uint32_t Step = 0; Step < limits::kMaxPassedBlocks;
         From = To, To = Forward[To], ++Step) {
      if (To == Next)
        return !unwrittenResult(From, To);
      if (Forward[To] == NoBlock || Emitted[To] || Structure->Placed[To] ||
          Structure->OnlyFrom[To] != From || Structure->HeadsLoop[To] ||
          !Structure->after(To).empty() || writtenReturn(To))
        return false;
    }
    return false;
  };
  const auto Pass = [&](uint32_t To) {
    for (; To != Next; To = Forward[To])
      Emitted[To] = 1;
  };
  if (Then == Arm::Inline && Passes(Whole.TakenFrom, Whole.Taken)) {
    Pass(Whole.Taken);
    Then = Arm::Falls;
  }
  if (Else == Arm::Inline && Passes(Whole.ElseFrom, Whole.Else)) {
    Pass(Whole.Else);
    Else = Arm::Falls;
  }
  auto Simple = [](Arm Kind) {
    return Kind == Arm::Continue || Kind == Arm::Break || Kind == Arm::Goto ||
           Kind == Arm::Leaves;
  };
  const auto BeginTest = [&] {
    mark(End.Address);
    for (const JoinedTest &Test : llvm::drop_begin(Whole.Tests))
      for (const Statement &Joined : Body->statements(Body->Blocks[Test.Block]))
        mark(Joined.Address);
    indent();
  };
  auto If = [&](bool Negated) {
    if (Dry)
      return;
    BeginTest();
    Out->append("if (");
    tests(Whole, Whole.Tests.size(), Negated, PrecLowest);
    Out->append(") ");
  };
  auto Done = [&] {
    if (!Dry) {
      UseAssigned = false;
      Assigned.clear();
    }
  };
  auto Open = [&] {
    if (!Dry)
      Out->append("{\n");
    ++Level;
  };
  auto Close = [&] {
    --Level;
    if (!Dry) {
      indent();
      Out->append("}\n");
    }
  };
  // The test that decides whether a loop is entered, where it is the loop's
  // own and the line that opens the loop carries it: the way to the loop is
  // written as what follows, and nothing for the test or the other way.
  if (const uint32_t Left = GuardsLeftOut[X]) {
    const LoopTest &Top = LoopTests[Left - 1];
    const uint32_t To = Top.Enters != NoBlock ? Top.Enters : Top.Head;
    const bool Taken = Whole.Taken == To;
    const Arm In = Taken ? Then : Else;
    if (Dry && !(Whole.Tests.size() == 1 && (Taken || Whole.Else == To) &&
                 (In == Arm::Inline || In == Arm::Falls))) {
      refuseTop(Left - 1);
    } else {
      Done();
      GuardsStood[X] = 1;
      if (!Dry)
        mark(End.Address);
      // What the way past the loop passes before it joins the way out of
      // the loop, or returns, is written nowhere where nothing else leads
      // to it.
      for (uint32_t Id = Taken ? Whole.Else : Whole.Taken, From = X;
           Id != NoBlock && Id != Next && Id != Top.Joins &&
           Structure->OnlyFrom[Id] == From && !Structure->Placed[Id] &&
           (Forward[Id] != NoBlock || onlyReturns(Id) ||
            Top.Joins != NoBlock);) {
        Emitted[Id] = 1;
        const Block &Passed = Graph->Blocks[Id];
        From = Id;
        Id = Forward[Id] != NoBlock    ? Forward[Id]
             : Passed.Taken != NoBlock ? Passed.Taken
                                       : Passed.Next;
      }
      return arm(In, X, To, Next);
    }
  }
  // A loop that holds nothing but the tests of one condition waits until
  // the condition fails: `while (a && b);`. One way leaves as the loop's
  // `break` does and the other goes round again, and nothing was written
  // for the loop before its head's test, which would be computed each
  // time round: the line that opened the loop is this line instead.
  if (!Dry && !Around.empty() && Around.back().IsLoop &&
      Around.back().Head == X && Next == X && !Around.back().Waits &&
      !TestsAtTop[X] && Out->size() == Around.back().LineEnd &&
      ((Then == Arm::Falls && Else == Arm::Break) ||
       (Then == Arm::Break && Else == Arm::Falls))) {
    const bool Repeats = Then == Arm::Falls;
    Enclosing &Loop = Around.back();
    Out->resize(Loop.LineBegin);
    if (LineMarks)
      for (auto &Mark : llvm::reverse(*LineMarks)) {
        if (Mark.first <= Loop.LineBegin)
          break;
        Mark.first = Loop.LineBegin;
      }
    mark(End.Address);
    for (const JoinedTest &Test : llvm::drop_begin(Whole.Tests))
      for (const Statement &Joined : Body->statements(Body->Blocks[Test.Block]))
        mark(Joined.Address);
    Out->append(4 * (Level - 1), ' ');
    Out->append("while (");
    tests(Whole, Whole.Tests.size(), /*Negated=*/!Repeats, PrecLowest);
    Out->append(");\n");
    Done();
    passTo(Arm::Break, Repeats ? Whole.ElseFrom : Whole.TakenFrom,
           Repeats ? Whole.Else : Whole.Taken);
    Loop.BreakUsed = true;
    Loop.Waits = true;
    return true;
  }
  // A loop whose head asks whether to go on, before anything else is
  // written for the loop, opens with that test: `while (i < n) {`. One way
  // leaves as the loop's `break` does and the other goes on into the loop.
  // The test is computed each time round either way, and a `continue`
  // comes to it as it came to the head.
  if (!Dry && !Around.empty() && Around.back().IsLoop &&
      Around.back().Head == X && !Around.back().Waits && !TestsAtTop[X] &&
      Out->size() == Around.back().LineEnd &&
      (Then == Arm::Break) != (Else == Arm::Break)) {
    const bool Leaves = Then == Arm::Break;
    if (const Arm On = Leaves ? Else : Then;
        On == Arm::Falls || On == Arm::Inline) {
      Enclosing &Loop = Around.back();
      Out->resize(Loop.LineBegin);
      if (LineMarks)
        for (auto &Mark : llvm::reverse(*LineMarks)) {
          if (Mark.first <= Loop.LineBegin)
            break;
          Mark.first = Loop.LineBegin;
        }
      mark(End.Address);
      for (const JoinedTest &Test : llvm::drop_begin(Whole.Tests))
        for (const Statement &Joined :
             Body->statements(Body->Blocks[Test.Block]))
          mark(Joined.Address);
      Out->append(4 * (Level - 1), ' ');
      Out->append("while (");
      tests(Whole, Whole.Tests.size(), /*Negated=*/Leaves, PrecLowest);
      Out->append(") {\n");
      Loop.LineEnd = Out->size();
      Done();
      passTo(Arm::Break, Leaves ? Whole.TakenFrom : Whole.ElseFrom,
             Leaves ? Whole.Taken : Whole.Else);
      Loop.BreakUsed = true;
      return Leaves ? arm(Else, Whole.ElseFrom, Whole.Else, Next)
                    : arm(Then, Whole.TakenFrom, Whole.Taken, Next);
    }
  }
  // The test a loop's text ends with, one way going round and the other
  // leaving the loop, is the loop's own where it holds whenever the loop
  // is entered: the line that opens the loop carries it, and nothing is
  // written for it here. Leaving the loop is then running off its end,
  // which is what a `break` does: where the way out is written as
  // anything else, the loop first has to lead on to where this test
  // leaves it for, and so with a test before the loop that has to go.
  if (!Around.empty() && Around.back().IsLoop && Next == Around.back().Head &&
      Whole.Tests.size() == 1 && (Then == Arm::Falls) != (Else == Arm::Falls)) {
    Enclosing &Loop = Around.back();
    const bool Repeats = Then == Arm::Falls;
    const bool Breaks = (Repeats ? Else : Then) == Arm::Break;
    if (Dry)
      if (const LoopTest *Top = loopTest(Loop.Head); Top && Top->Latch == X) {
        const auto Index = static_cast<uint32_t>(Top - LoopTests.begin());
        if (TopState[Index] == TopUndecided && Breaks)
          TopState[Index] = TopApplied;
        if (TopState[Index] == TopApplied && Breaks)
          TestsAtTop[Loop.Head] = Index + 1;
        else if (TopState[Index] != TopRefused)
          TopsWanted.push_back(Index);
      }
    if (TestsAtTop[Loop.Head]) {
      Done();
      passTo(Arm::Break, Repeats ? Whole.ElseFrom : Whole.TakenFrom,
             Repeats ? Whole.Else : Whole.Taken);
      Loop.BreakUsed = true;
      return true;
    }
  }
  // The branch each way leaves from: this block's, or a joined test's.
  const auto EndOf = [&](uint32_t From) {
    return From == X ? &End : &Body->statements(Body->Blocks[From]).back();
  };
  if (Else == Arm::None) {
    const Statement &Last = Body->statements(Body->Blocks[X]).back();
    if (Last.Kind == StatementKind::RunsInto ||
        Last.PrintedCleanup == Statement::Cleanup::Symbolic) {
      If(true);
      Done();
      if (!Dry) {
        followingTransfer(Last);
        if (Simple(Then))
          mark(End.Address);
      }
      return arm(Then, Whole.TakenFrom, Whole.Taken, Next);
    }
  }
  if (Then == Arm::Falls && (Else == Arm::Falls || Else == Arm::None)) {
    // The arms can disappear when their only result is dead. Calls folded
    // into the condition must still run, with the same short-circuiting.
    if (!Dry && !CallsInTests.empty() &&
        llvm::any_of(Whole.Tests, [&](const JoinedTest &Test) {
          return llvm::is_contained(CallsInTests, callInTest(Test.Block));
        })) {
      BeginTest();
      Out->append("(void)(");
      tests(Whole, Whole.Tests.size(), /*Negated=*/false, PrecLowest);
      Out->append(");\n");
    }
    Done();
    return true;
  }
  if (Else == Arm::None) {
    // Only the jump continues in this function.
    If(false);
    Done();
    if (Simple(Then)) {
      passTo(Then, Whole.TakenFrom, Whole.Taken);
      jump(Then, Whole.Taken, EndOf(Whole.TakenFrom));
      if (!Dry)
        Out->push_back('\n');
      return false;
    }
    Open();
    const bool Falls = arm(Then, Whole.TakenFrom, Whole.Taken, Next);
    Close();
    return Falls;
  }
  if (Then == Arm::Falls || Simple(Else)) {
    // if (!c) <else side>; the taken side follows.
    If(true);
    Done();
    if (Simple(Else)) {
      passTo(Else, Whole.ElseFrom, Whole.Else);
      jump(Else, Whole.Else, EndOf(Whole.ElseFrom));
      if (!Dry)
        Out->push_back('\n');
      return arm(Then, Whole.TakenFrom, Whole.Taken, Next);
    }
    Open();
    arm(Else, Whole.ElseFrom, Whole.Else, Next);
    Close();
    return true;
  }
  // The way on that the code keeps right after the test is what the source
  // put inside its `if` where that way never comes back: it ends in a call
  // that does not return, or it is the `return;` of a function that returns
  // nothing. What the jump skips to follows the `if`.
  const auto EndsThere = [&](uint32_t To) {
    if (writtenReturn(To))
      return true;
    const Block &B = Graph->Blocks[To];
    if (B.Taken != NoBlock || B.Next != NoBlock || B.CaseCount != 0 ||
        Structure->HeadsLoop[To])
      return false;
    const llvm::ArrayRef<Statement> Statements =
        Body->statements(Body->Blocks[To]);
    if (Statements.empty())
      return false;
    const Statement &Last = Statements.back();
    return (Last.Kind == StatementKind::Call && Last.NeverReturns) ||
           (Statements.size() == 1 && Last.Kind == StatementKind::Return &&
            Flow->returnsNothing());
  };
  // So is a way on that only runs to where the loop's `break` goes: the
  // body of an `if` that ends in `break`.
  const auto Breaks = [&](uint32_t To) {
    const Block &B = Graph->Blocks[To];
    if (Around.empty() || endOf(To) || B.CaseCount != 0 ||
        Structure->HeadsLoop[To] || !Structure->after(To).empty() ||
        Survivor[To] != NoBlock)
      return false;
    const uint32_t Onward = B.Taken != NoBlock ? B.Taken : B.Next;
    return Onward != NoBlock && armOf(To, Onward, Next) == Arm::Break;
  };
  // A function that returns nothing may end with a choice between
  // returning at once and one more statement. `if (c) statement;` and
  // `if (!c) return; statement;` compile to the same code where nothing
  // marks the return, and the first is what a source usually has where one
  // statement is all that is left: the statement is written under the
  // `if`, and nothing for the way that only returns. A return the code
  // wrote as a jump of its own is a `return;` of the source and stays.
  const auto ReturnsAtOnce = [&](uint32_t To) {
    return Graph->Blocks[To].PredCount == 1 && onlyReturns(To) &&
           Flow->returnsNothing() && !Graph->Blocks[To].LandingPad;
  };
  const auto OneStatementLeft = [&](uint32_t To) {
    const Block &B = Graph->Blocks[To];
    if (B.PredCount != 1 || B.Taken != NoBlock || B.Next != NoBlock ||
        B.CaseCount != 0 || B.ExceptionEntry || B.LandingPad ||
        Structure->HeadsLoop[To])
      return false;
    const BlockBody &Block = Body->Blocks[To];
    unsigned Written = 0;
    bool Ends = false;
    for (uint32_t I = Block.FirstStatement;
         I != Block.FirstStatement + Block.StatementCount; ++I) {
      if (Saves[I])
        continue;
      const Statement &S = Body->Statements[I];
      switch (S.Kind) {
      case StatementKind::Return:
        Ends = true;
        break;
      case StatementKind::TailCall:
        Ends = true;
        ++Written;
        break;
      case StatementKind::Call:
        Ends |= S.NeverReturns;
        ++Written;
        break;
      case StatementKind::Store:
      case StatementKind::Intrinsic:
      case StatementKind::Atomic:
      case StatementKind::DeviceAccess:
        ++Written;
        break;
      default:
        return false;
      }
    }
    return Ends && Written == 1;
  };
  if (Level == 1 && Around.empty() && Next == NoBlock && Then == Arm::Inline &&
      Else == Arm::Inline) {
    const bool OnElse =
        ReturnsAtOnce(Whole.Taken) && OneStatementLeft(Whole.Else);
    if (OnElse ||
        (ReturnsAtOnce(Whole.Else) && OneStatementLeft(Whole.Taken))) {
      If(OnElse);
      Done();
      // The way that only returns is written by the function's end.
      Emitted[OnElse ? Whole.Taken : Whole.Else] = 1;
      Open();
      arm(OnElse ? Else : Then, OnElse ? Whole.ElseFrom : Whole.TakenFrom,
          OnElse ? Whole.Else : Whole.Taken, Next);
      // Running out of the `if` ends the function as the statement's own
      // `return;` does.
      if (!Dry) {
        std::string &Line = InsertionScratch;
        Line.assign(Level * 4, ' ');
        Line.append("return;\n");
        if (llvm::StringRef(*Out).ends_with(Line)) {
          Out->resize(Out->size() - Line.size());
          if (LineMarks)
            while (!LineMarks->empty() &&
                   LineMarks->back().first >= Out->size())
              LineMarks->pop_back();
        }
      }
      Close();
      return true;
    }
  }
  if (Else == Arm::Inline && !Simple(Then) &&
      (EndsThere(Whole.Else) || Breaks(Whole.Else))) {
    If(true);
    Done();
    Open();
    arm(Else, Whole.ElseFrom, Whole.Else, Next);
    Close();
    return arm(Then, Whole.TakenFrom, Whole.Taken, Next);
  }
  // Of two ways that are both written as arms, the one the code keeps
  // right after the test is the `if` where the code has the other laid
  // out as its `else`: right after it, with a jump over it where the
  // first ends. That is how a compiler lays out an `if` with an `else` it
  // does not reorder. The way the jump goes to then follows as the
  // `else`, or simply follows where the first never comes back. A way the
  // code keeps elsewhere, as one a compiler moved out of line, is the
  // `if` itself, written first as before, and so is one that never comes
  // back, which reads as the source's early way out.
  if (Else == Arm::Inline && Then == Arm::Inline && !EndsThere(Whole.Taken) &&
      laidOutAsElse(Whole.Else, Whole.Taken)) {
    If(true);
    Done();
    Open();
    const bool ElseFalls = arm(Else, Whole.ElseFrom, Whole.Else, Next);
    Close();
    if (!ElseFalls)
      return arm(Then, Whole.TakenFrom, Whole.Taken, Next);
    if (!Dry) {
      indent();
      Out->append("else ");
    }
    Open();
    arm(Then, Whole.TakenFrom, Whole.Taken, Next);
    Close();
    return true;
  }
  If(false);
  Done();
  if (Simple(Then)) {
    passTo(Then, Whole.TakenFrom, Whole.Taken);
    jump(Then, Whole.Taken, EndOf(Whole.TakenFrom));
    if (!Dry)
      Out->push_back('\n');
    return arm(Else, Whole.ElseFrom, Whole.Else, Next);
  }
  Open();
  const bool ThenFalls = arm(Then, Whole.TakenFrom, Whole.Taken, Next);
  Close();
  if (Else == Arm::Falls)
    return true;
  if (!ThenFalls)
    return arm(Else, Whole.ElseFrom, Whole.Else, Next);
  if (!Dry) {
    indent();
    Out->append("else ");
  }
  Open();
  arm(Else, Whole.ElseFrom, Whole.Else, Next);
  Close();
  return true;
}

bool FunctionPrinter::table(uint32_t X, const Statement &End, uint32_t Next) {
  const Block &G = Graph->Blocks[X];
  const llvm::ArrayRef<uint32_t> Cases = Graph->cases(G);
  if (End.B == NoValue && Cases.size() == 1) {
    const uint32_t To = Cases.front();
    return arm(armOf(X, To, Next), X, To, Next);
  }
  if (!Dry) {
    mark(End.Address);
    indent();
    Out->append("switch (");
    operand(End.B, PrecLowest, Need::Number);
    Out->append(") {\n");
    if (End.Jump == JumpKind::Runtime) {
      indent();
      Out->append("default:\n");
      indent();
      Out->append("    goto *");
      value(End.A, PrecUnary);
      Out->append("; // runtime target, not followed");
      if (const auto Gap = Function->Gaps.find(End.Address);
          Gap != Function->Gaps.end()) {
        Out->append(" (");
        Out->append(Gap->second.Reason);
        Out->push_back(')');
      }
      Out->push_back('\n');
    }
    UseAssigned = false;
    Assigned.clear();
  }
  // Where the address itself tells the cases apart, they are addresses.
  bool ByAddress = true;
  for (size_t I = 0; I < Cases.size() && ByAddress; ++I)
    ByAddress =
        Graph->CaseIndices[G.FirstCase + I] ==
        static_cast<uint32_t>(
            Function->Instructions[Graph->Blocks[Cases[I]].First].Address);
  Around.push_back({false, X, Next, false});
  bool Falls = false;
  for (size_t I = 0; I < Cases.size(); ++I) {
    const uint32_t To = Cases[I];
    // Each destination once, where its first index stands, with every
    // index that selects it.
    bool Earlier = false;
    for (size_t J = 0; J < I && !Earlier; ++J)
      Earlier = Cases[J] == To;
    if (Earlier)
      continue;
    if (!Dry)
      for (size_t J = I; J < Cases.size(); ++J)
        if (Cases[J] == To) {
          indent();
          Out->append("case ");
          if (ByAddress) {
            Out->append("0x");
            hex(Graph->CaseIndices[G.FirstCase + J]);
          } else {
            decimal(Graph->CaseIndices[G.FirstCase + J]);
          }
          Out->append(":\n");
        }
    ++Level;
    const Arm Kind = armOf(X, To, NoBlock);
    if (Kind == Arm::Inline) {
      if (tree(To, Next)) {
        Falls = true;
        if (!Dry) {
          indent();
          Out->append("break;\n");
        }
      }
    } else {
      arm(Kind, X, To, NoBlock);
    }
    --Level;
  }
  Falls |= Around.back().BreakUsed;
  Around.pop_back();
  if (!Dry) {
    // The values the table has no entry for, where nothing keeps them out:
    // what the machine reads for one is no address of code.
    if (const auto Note = Function->RuntimeNotes.find(End.Address);
        End.Jump == JumpKind::Table && Note != Function->RuntimeNotes.end()) {
      indent();
      Out->append("default:\n");
      indent();
      Out->append("    __builtin_trap(); // ");
      Out->append(Note->second);
      Out->push_back('\n');
    }
    indent();
    Out->append("}\n");
  }
  return Falls;
}

bool FunctionPrinter::own(uint32_t X, uint32_t Next) {
  // The block, and then each block that alone follows it on the same
  // level, without nesting calls for a long chain.
  while (true) {
    const Block &G = Graph->Blocks[X];
    const Statement *End = endOf(X);
    const llvm::ArrayRef<Statement> Statements =
        Body->statements(Body->Blocks[X]);
    // Where the block goes straight on, and the block that only returns
    // which that leads to: the block then ends with the return itself.
    const uint32_t Onward = End ? NoBlock : onward(X);
    Selected = {};
    if (End && End->Kind == StatementKind::Branch) {
      if (ChosenFor != X)
        choose(X, *End);
      select(Next);
    } else {
      Chosen.Tests.clear();
    }
    ChosenFor = NoBlock;
    uint32_t Tail = Onward != NoBlock && Level < limits::kMaxNesting
                        ? returnAt(Onward)
                        : NoBlock;
    // The block runs straight on to what is written next, which is where
    // the paths to a shared return join: that return is written once,
    // there. A return of what each path set for it stays each path's own.
    if (Tail != NoBlock && Onward == Next && !returnsWhatEachPathSet(Tail) &&
        !unwrittenResult(X, Onward) && !writtenReturn(X)) {
      // A single assignment to a work register may itself be the return,
      // even through a low-word projection in the common epilogue.
      const auto Outputs = Body->outs(Body->Blocks[X]);
      if (Outputs.size() != 1 ||
          !returnsLiteral(Tail, Outputs.front().Cell, Outputs.front().V))
        Tail = NoBlock;
    }
    // Likewise where it runs on to where the loop's `break` goes: the
    // return after the loop is written once, and this way to it is the
    // `break`.
    if (Tail != NoBlock && !Around.empty() && !returnsWhatEachPathSet(Tail) &&
        !unwrittenResult(X, Onward) && armOf(X, Onward, Next) == Arm::Break)
      Tail = NoBlock;
    if (!Dry && !blockBody(X, Tail) && Tail != NoBlock)
      copy(X, Tail);
    // A function ends where its text does, so a `return;` its own tree
    // ends with says nothing where the function returns nothing, or where
    // no way out of it returns a value. A label keeps the statement it
    // names.
    if (!Dry && Next == NoBlock && Level == 1 && Around.empty()) {
      constexpr llvm::StringLiteral Line("    return;\n");
      const llvm::StringRef Written(*Out);
      if (Written.ends_with(Line) &&
          !Written.drop_back(Line.size()).ends_with(":\n")) {
        EndingReturnEnd = Out->size();
        EndingReturnBegin = EndingReturnEnd - Line.size();
      }
    }
    if (Tail != NoBlock) {
      // The blocks passed on the way that nothing else leads to are
      // written by this.
      for (uint32_t Id = Onward, From = X;; From = Id, Id = Forward[Id]) {
        if (Structure->OnlyFrom[Id] == From && !Structure->Placed[Id])
          Emitted[Id] = 1;
        if (Id == Tail)
          break;
      }
      if (!Dry) {
        UseAssigned = false;
        Assigned.clear();
      }
      return false;
    }
    if (End && End->Kind == StatementKind::Branch)
      return branch(X, *End, Next);
    if (End && (End->Jump == JumpKind::Table ||
                (End->Jump == JumpKind::Runtime && G.CaseCount)))
      return table(X, *End, Next);
    if (!Dry) {
      UseAssigned = false;
      Assigned.clear();
    }
    if (End) {
      if (!Dry) {
        if (Function->Instructions[G.First + G.Count - 1].Size)
          mark(End->Address);
        indent();
        if (End->Kind == StatementKind::Gap) {
          const auto &Last = Function->Instructions[G.First + G.Count - 1];
          if (Last.Leaves == Transfer::Return) {
            Out->append("__asm__(\"ret");
            if (Last.Size == 3) {
              Out->push_back(' ');
              Out->append(std::to_string(Last.Pops));
            }
            Out->append("\"); // Incomplete path. Stack pointer at RET does "
                        "not establish a return to the caller.\n");
          } else if (const auto Raw = Function->RuntimeNotes.find(End->Address);
                     Raw != Function->RuntimeNotes.end()) {
            Out->append(Raw->second);
            Out->push_back('\n');
          } else {
            // A path can stop at a boundary with no decoded instruction.
            // A direct jump to it may be the only instruction in the
            // listing. Anchor the transfer, never the missing destination.
            const bool MissingTarget = !Last.Size && Image.Arch == Arch::X86 &&
                                       Image.Format == BinaryFormat::COFF;
            if (MissingTarget)
              for (uint32_t Pred : Graph->preds(G)) {
                const Block &From = Graph->Blocks[Pred];
                const auto &Jump =
                    Function->Instructions[From.First + From.Count - 1];
                if (Jump.Leaves != Transfer::Jump || !Jump.Size ||
                    Jump.Target != End->Address)
                  continue;
                mark(Jump.Address);
                Out->append("goto *0x");
                hex(Jump.Target);
                Out->append("; ");
                break;
              }
            // With only a straight prefix, there may be no printed
            // statement to select. Anchor its last real instruction.
            const auto &Gap = Function->Gaps.find(End->Address)->second;
            if ((Gap.CrossesEntry || Gap.StackBoundary) && G.Count > 1 &&
                LineMarks && LineMarks->empty())
              mark(Function->Instructions[G.First + G.Count - 2].Address);
            Out->append("// Incomplete path, ");
            Out->append(Gap.Reason);
            Out->append(". Further path not followed.\n");
          }
        } else if (End->PrintedCleanup == Statement::Cleanup::Symbolic) {
          followingTransfer(*End);
        } else if (End->Jump == JumpKind::Tail) {
          if (!Flow->returnsNothing()) {
            ReturnsCalled = true;
            Out->append("return ");
          }
          callExpression(*End, /*AsBits=*/!Flow->returnsNothing());
          Out->append(jumpNote(End->Target));
          if (Flow->returnsNothing()) {
            indent();
            Out->append("return;\n");
            // As for any `return;` the function's own tree ends with.
            if (Next == NoBlock && Level == 1 && Around.empty()) {
              EndingReturnEnd = Out->size();
              EndingReturnBegin =
                  EndingReturnEnd - llvm::StringRef("    return;\n").size();
            }
          }
        } else {
          Out->append("goto *");
          if (End->A != NoValue) {
            value(End->A, PrecUnary);
          } else {
            Out->append("g_");
            hex(End->Target);
          }
          Out->append("; // runtime target, not followed");
          if (const auto Note = Function->RuntimeNotes.find(End->Address);
              Note != Function->RuntimeNotes.end()) {
            Out->append(" (");
            Out->append(Note->second);
            Out->push_back(')');
          }
          if (const auto It = Function->Gaps.find(End->Address);
              It != Function->Gaps.end()) {
            Out->append(" at 0x");
            hex(End->Address);
            Out->append(" (");
            Out->append(It->second.Reason);
            Out->push_back(')');
          }
          Out->push_back('\n');
        }
      }
      return false;
    }
    const uint32_t To = Onward;
    if (To == NoBlock)
      return false;
    const Arm Kind = armOf(X, To, Next);
    if (Kind == Arm::Inline && !Structure->HeadsLoop[To] &&
        Structure->after(To).empty()) {
      Emitted[To] = 1;
      X = To;
      continue;
    }
    (void)Statements;
    return arm(Kind, X, To, Next);
  }
}

uint32_t FunctionPrinter::firstWritten(llvm::ArrayRef<uint32_t> Blocks,
                                       size_t From, uint32_t Next) const {
  // The next of the blocks that is written: not one left out, and not one
  // that nothing reaches.
  for (size_t I = From; I < Blocks.size(); ++I)
    if (!Omitted[Blocks[I]] && !Dead[Blocks[I]])
      return Blocks[I];
  return Next;
}

void FunctionPrinter::unreached(uint32_t Id) {
  // Once a return has been written on its incoming edges, no text is
  // needed for the return block or the blocks it dominates. Index the
  // immediate dominators on the first such omission in this walk. Reading
  // every block's chain for each omitted return can take cubic time.
  if (Dominated.empty()) {
    Dominated.resize(Graph->Blocks.size());
    for (uint32_t Other : Graph->Order) {
      const uint32_t Parent = Graph->Blocks[Other].Dominator;
      if (Parent != NoBlock)
        Dominated[Other].Sibling =
            std::exchange(Dominated[Parent].FirstChild, Other);
    }
  }
  // Emitted only grows during a walk. Consume each list once, even if
  // another omitted block dominates a subtree we already visited.
  llvm::SmallVector<uint32_t> Subtree{Id};
  while (!Subtree.empty()) {
    const uint32_t Root = Subtree.pop_back_val();
    Emitted[Root] = 1;
    for (uint32_t Child = std::exchange(Dominated[Root].FirstChild, NoBlock);
         Child != NoBlock; Child = Dominated[Child].Sibling)
      Subtree.push_back(Child);
  }
}

uint32_t FunctionPrinter::sharedArm(uint32_t X) {
  const Statement *End = endOf(X);
  if (!End || End->Kind != StatementKind::Branch)
    return NoBlock;
  choose(X, *End);
  ChosenFor = X;
  if (Chosen.Tests.size() < 2)
    return NoBlock;
  for (uint32_t Side : {Chosen.Else, Chosen.Taken}) {
    if (Side == NoBlock || Emitted[Side] || Omitted[Side] || Dead[Side] ||
        !Structure->Placed[Side] || Structure->HeadsLoop[Side] ||
        Graph->Blocks[Side].ExceptionEntry)
      continue;
    unsigned Tests = 0;
    bool Others = false;
    for (uint32_t Pred : Graph->preds(Graph->Blocks[Side])) {
      if (llvm::any_of(Chosen.Tests, [&](const JoinedTest &Test) {
            return Test.Block == Pred;
          }))
        ++Tests;
      else
        Others = true;
    }
    if (!Others && Tests >= 2)
      return Side;
  }
  return NoBlock;
}

bool FunctionPrinter::sequence(uint32_t X, uint32_t Next) {
  const llvm::ArrayRef<uint32_t> After = Structure->after(X);
  // Where several tests of one condition lead when it fails, or when it
  // holds, is one arm of its `if`, written in it: what the `if` goes on to
  // is the block after that one.
  uint32_t First = firstWritten(After, 0, Next);
  uint32_t Arm = sharedArm(X);
  if (Arm != NoBlock && Arm == First && Level < limits::kMaxNesting) {
    const size_t At = llvm::find(After, Arm) - After.begin();
    First = firstWritten(After, At + 1, Next);
  } else {
    Arm = NoBlock;
  }
  JoinArm = Arm;
  bool Falls = own(X, First);
  JoinArm = NoBlock;
  for (size_t I = 0; I < After.size(); ++I) {
    const uint32_t Id = After[I];
    if (Omitted[Id] || (Id == Arm && Emitted[Id]))
      continue;
    if (Dead[Id]) {
      unreached(Id);
      continue;
    }
    if (Dry) {
      Sequenced[Id] = 1;
      if (Falls)
        FallenInto[Id] = 1;
    }
    Falls = tree(Id, firstWritten(After, I + 1, Next));
  }
  return Falls;
}

bool FunctionPrinter::tree(uint32_t X, uint32_t Next) {
  Emitted[X] = 1;
  if (!Structure->HeadsLoop[X])
    return sequence(X, Next);
  // A loop: its blocks, then the blocks it leads out to. Leaving it
  // reaches the first of those, or whatever follows the loop; or, where
  // the loop's opening line carries its test, the block that test leaves
  // the loop for, which then comes first of them.
  llvm::ArrayRef<uint32_t> Exits = Structure->exits(X);
  const uint32_t Leads = ExitOf[X];
  llvm::SmallVector<uint32_t, 8> Reordered;
  if (Leads != NoBlock && llvm::is_contained(Exits, Leads)) {
    Reordered.push_back(Leads);
    llvm::copy_if(Exits, std::back_inserter(Reordered),
                  [&](uint32_t Id) { return Id != Leads; });
    Exits = Reordered;
  }
  const uint32_t First = firstWritten(Exits, 0, Next);
  if (!Dry) {
    if (NeedsLabel[X]) {
      // A jump to the loop's head from outside it lands before the loop.
      label(X);
      Out->append(":\n");
      NeedsLabel[X] = 2;
    }
  }
  Around.push_back({true, X, Leads != NoBlock ? Leads : First, false});
  if (!Dry) {
    Around.back().LineBegin = Out->size();
    if (const uint32_t Test = TestsAtTop[X]) {
      // The test the loop's last block ends with, which holds whenever
      // the loop is entered: the loop's own, as the source had it.
      const LoopTest &Top = LoopTests[Test - 1];
      mark(Body->statements(Body->Blocks[Top.Latch]).back().Address);
      indent();
      Out->append("while (");
      const bool Was = UseAssigned;
      UseAssigned = false;
      condition(Top.Test, Top.Fails, PrecLowest);
      UseAssigned = Was;
      Out->append(") {\n");
    } else {
      indent();
      Out->append("while (1) {\n");
    }
    Around.back().LineEnd = Out->size();
  }
  ++Level;
  sequence(X, X);
  bool Falls = Around.back().BreakUsed;
  const bool Waits = Around.back().Waits;
  Around.pop_back();
  --Level;
  if (!Dry && !Waits) {
    indent();
    Out->append("}\n");
  }
  // Where leaving the loop leads is not what is written next, nor comes
  // to it through blocks that write nothing: the way there is written.
  if (Leads != NoBlock && Leads != First && Falls) {
    const uint32_t From = loopTest(X)->Latch;
    uint32_t Lands = Leads;
    for (unsigned Step = 0; Lands != First && Forward[Lands] != NoBlock &&
                            Step < limits::kMaxPassedBlocks;
         ++Step)
      Lands = Forward[Lands];
    if (Lands != First)
      Falls = arm(armOf(From, Leads, First), From, Leads, First);
    else
      for (uint32_t Id = Leads, Before = From; Id != First;
           Before = Id, Id = Forward[Id])
        if (Structure->OnlyFrom[Id] == Before && !Structure->Placed[Id])
          Emitted[Id] = 1;
  }
  for (size_t I = 0; I < Exits.size(); ++I) {
    const uint32_t Id = Exits[I];
    if (Omitted[Id])
      continue;
    if (Dead[Id]) {
      unreached(Id);
      continue;
    }
    if (Dry) {
      Sequenced[Id] = 1;
      if (Falls)
        FallenInto[Id] = 1;
    }
    Falls = tree(Id, firstWritten(Exits, I + 1, Next));
  }
  return Falls;
}

void FunctionPrinter::walk() {
  Emitted.assign(Graph->Blocks.size(), 0);
  Dominated.clear();
  Around.clear();
  Level = 1;
  if (Dry) {
    Sequenced.assign(Graph->Blocks.size(), 0);
    FallenInto.assign(Graph->Blocks.size(), 0);
  }
  if (Graph->Entry != NoBlock)
    tree(Graph->Entry, NoBlock);
  // Where unwinding enters, and anything the nesting did not reach: each
  // is written once, under a label.
  for (uint32_t Id : Graph->Order)
    if (!Emitted[Id] && !Omitted[Id] && !Dead[Id]) {
      if (!Graph->Blocks[Id].ExceptionEntry)
        NeedsLabel[Id] = 1;
      tree(Id, NoBlock);
    }
}

void FunctionPrinter::findProtector() {
  const size_t Blocks = Graph->Blocks.size();
  Survivor.assign(Blocks, NoBlock);
  Omitted.assign(Blocks, 0);
  Protected = false;
  if (!Body->Unknowns.empty() || !Registers.ProtectorFailure ||
      Graph->Entry == NoBlock)
    return;
  // The guard is as wide as an address.
  const unsigned Guard = Registers.AddressBytes;
  // A function that writes the register the guard is found by reads it
  // elsewhere than this follows.
  if (Registers.ProtectorRegister != UINT32_MAX)
    for (uint32_t Id : Graph->Order)
      for (const CellValue &Out : Body->outs(Body->Blocks[Id]))
        if (Out.Cell == Registers.ProtectorRegister)
          return;
  const auto ImportAt = [&](va_t Slot) { return Names.importAt(Slot); };
  auto IsGuard = [&](Value V) {
    return Registers.readsProtectorGuard(Values, V, ImportAt);
  };
  // The guard stored into the frame where the function starts: in its
  // first block, or in the first block after blocks that only store and
  // test, as the saves of the argument registers for a variable argument
  // list do, which every later block then comes after.
  uint32_t Kept = NoStatement, KeptIn = NoBlock;
  for (uint32_t Id : Graph->Order) {
    const BlockBody &First = Body->Blocks[Id];
    bool OnlyStores = true;
    for (uint32_t I = First.FirstStatement;
         I != First.FirstStatement + First.StatementCount && OnlyStores; ++I) {
      const Statement &S = Body->Statements[I];
      if (S.Kind == StatementKind::Store && S.Space == 0 && S.Size == Guard &&
          Values.isStack(S.A) && IsGuard(S.B)) {
        Kept = I;
        KeptIn = Id;
        break;
      }
      OnlyStores =
          S.Kind == StatementKind::Store || S.Kind == StatementKind::Branch ||
          (S.Kind == StatementKind::Intrinsic &&
           static_cast<Intrinsic>(S.Target) == Intrinsic::RequireAligned);
    }
    if (Kept != NoStatement || !OnlyStores)
      break;
  }
  if (Kept == NoStatement)
    return;
  if (KeptIn != Graph->Entry) {
    bool After = false;
    for (uint32_t Id : Graph->Order) {
      if (After && !Graph->dominates(KeptIn, Id))
        return;
      After |= Id == KeptIn;
    }
  }
  const int64_t Offset = Values.stackOffset(Body->Statements[Kept].A);
  auto Overlaps = [&](int64_t At, unsigned Size) {
    return At < Offset + int64_t(Guard) && Offset < At + int64_t(Size);
  };
  auto IsKept = [&](Value V) {
    const ValueNode &N = Values.node(V);
    return N.Kind == ValueKind::Load && N.Size == Guard && N.Aux == 0 &&
           Values.isStack(N.A) && Values.stackOffset(N.A) == Offset;
  };
  auto Compares = [&](const ValueNode &N) {
    return (IsKept(N.A) && IsGuard(N.B)) || (IsKept(N.B) && IsGuard(N.A));
  };
  auto IsCheck = [&](Value V) {
    const ValueNode &N = Values.node(V);
    return N.Kind == ValueKind::Operation &&
           (N.Opcode == NdOp::INT_EQUAL || N.Opcode == NdOp::INT_NOTEQUAL) &&
           Compares(N);
  };
  // By value: whether it reads the slot, holds its address or reads the
  // guard; and, apart from those, whether it is the difference of the
  // kept guard and the guard, which is zero where the guard is intact.
  const size_t Nodes = Values.size();
  Touches.assign(Nodes, NoTouch);
  const ValueNode *const Node = Values.nodes().data();
  uint8_t *const Touch = Touches.data();
  for (Value V = 1; V < Nodes; ++V) {
    const ValueNode &N = Node[V];
    switch (N.Kind) {
    case ValueKind::Stack:
      Touch[V] = Overlaps(Values.stackOffset(V), 1);
      break;
    case ValueKind::Load:
      // A read of the guard counts too: where one is compared with
      // anything but the slot read by its own address, the function reads
      // the slot in a way this does not follow.
      Touch[V] = IsGuard(V) ? uint8_t(TouchesSlot)
                 : N.Aux == 0 && Values.isStack(N.A)
                     ? Overlaps(Values.stackOffset(N.A), N.Size)
                     : Touch[N.A] != NoTouch;
      break;
    case ValueKind::Operation:
      // The kept guard and the guard touch the slot themselves.
      Touch[V] = (Touch[N.A] | Touch[N.B] | Touch[N.C]) != NoTouch;
      if (Touch[V] != NoTouch &&
          (N.Opcode == NdOp::INT_SUB || N.Opcode == NdOp::INT_XOR) &&
          N.Size == Guard && Compares(N))
        Touch[V] = IntactZero;
      break;
    case ValueKind::Piece:
      Touch[V] = (Touch[N.A] | Touch[N.B]) != NoTouch;
      break;
    default:
      break;
    }
  }
  Touches[NoValue] = NoTouch;
  // A block that only calls the routine reporting an overwritten guard.
  auto Reports = [&](uint32_t Id) {
    if (Id == NoBlock)
      return false;
    llvm::ArrayRef<Statement> Statements = Body->statements(Body->Blocks[Id]);
    // Before the call, nothing but the stores that keep the module
    // register for it.
    while (Statements.size() > 1 &&
           Statements.front().Kind == StatementKind::Store &&
           Statements.front().Space == 0 &&
           Values.isStack(Statements.front().A) && Body->Module != NoValue &&
           Statements.front().B == Body->Module)
      Statements = Statements.drop_front();
    if (Statements.size() != 1 ||
        Statements.front().Kind != StatementKind::Call ||
        !Statements.front().NeverReturns || Statements.front().A != NoValue)
      return false;
    if (const std::string *Name = Names.importAt(Statements.front().Target))
      return *Name == Registers.ProtectorFailure;
    // Or the routine of the image itself that stands in for it.
    const auto *Own = Names.functionAt(Statements.front().Target);
    return Registers.ProtectorFailureOwn && Own &&
           *Own == Registers.ProtectorFailureOwn;
  };
  // Every other statement and every register carried out of a block must
  // leave the slot alone.
  Work.clear();
  for (uint32_t Id : Graph->Order) {
    const BlockBody &B = Body->Blocks[Id];
    const Block &G = Graph->Blocks[Id];
    for (uint32_t I = B.FirstStatement;
         I != B.FirstStatement + B.StatementCount; ++I) {
      const Statement &S = Body->Statements[I];
      if (I == Kept)
        continue;
      if (S.Kind == StatementKind::Branch && IsCheck(S.A)) {
        if (Reports(G.Taken) == Reports(G.Next))
          return;
        Work.push_back(I);
        continue;
      }
      if (S.Kind == StatementKind::Store && S.Space == 0 &&
          Values.isStack(S.A) && Overlaps(Values.stackOffset(S.A), S.Size))
        return;
      bool Touched = false;
      Flow->forEachUse(*Body, S,
                       [&](Value V) { Touched |= Touches[V] == TouchesSlot; });
      if (Touched)
        return;
    }
    for (const CellValue &Out : Body->outs(B))
      if (Touches[Out.V] == TouchesSlot && Flow->liveOut(Id, Out.Cell))
        return;
  }
  Protected = true;
  Saves[Kept] = 1;
  for (uint32_t I : Work) {
    const Statement &S = Body->Statements[I];
    const Block &G = Graph->Blocks[S.Block];
    const bool TakenReports = Reports(G.Taken);
    Saves[I] = 1;
    Survivor[S.Block] = TakenReports ? G.Next : G.Taken;
    Omitted[TakenReports ? G.Taken : G.Next] = 1;
  }
  // A report something else also reaches is still written.
  for (uint32_t Id : Graph->Order)
    if (Omitted[Id])
      for (uint32_t Pred : Graph->preds(Graph->Blocks[Id]))
        if (Survivor[Pred] == NoBlock)
          Omitted[Id] = 0;
}

void FunctionPrinter::findArgumentSaves() {
  // A function that takes a variable argument list stores the argument
  // registers its named parameters do not use where `va_arg` finds them.
  // The heading says `...` for all of that: the stores are left out where
  // nothing reads their slots by their own address.
  if (Graph->Entry == NoBlock || !Body->Unknowns.empty())
    return;
  // The frame slots read by their own address.
  llvm::SmallVector<std::pair<int64_t, int64_t>, 32> Reads;
  for (Value V = 1; V < Values.size(); ++V) {
    const ValueNode &N = Values.node(V);
    if (N.Kind == ValueKind::Load && N.Aux == 0 && Values.isStack(N.A))
      Reads.emplace_back(Values.stackOffset(N.A),
                         Values.stackOffset(N.A) + N.Size);
  }
  const auto ReadBack = [&](int64_t Offset, unsigned Size) {
    return llvm::any_of(Reads, [&](const std::pair<int64_t, int64_t> &Read) {
      return Read.first < Offset + int64_t(Size) && Offset < Read.second;
    });
  };
  // A value made only of what registers held where the function started.
  const auto Incoming = [&](Value Root, uint32_t Id) {
    llvm::SmallVector<Value, 8> Pending{Root};
    bool Register = false;
    for (unsigned Seen = 0; !Pending.empty(); ++Seen) {
      const ValueNode &N = Values.node(Pending.pop_back_val());
      if (Seen > limits::kMaxCallTestNodes)
        return false;
      if (N.Kind == ValueKind::Constant)
        continue;
      if (N.Kind == ValueKind::Entry) {
        if (N.B != Id || N.A == Registers.StackPointer ||
            Flow->writtenOnEntry(Id, N.A))
          return false;
        Register = true;
        continue;
      }
      if (N.Kind != ValueKind::Operation && N.Kind != ValueKind::Piece)
        return false;
      Pending.push_back(N.A);
      if (N.B != NoValue)
        Pending.push_back(N.B);
      if (N.Kind == ValueKind::Operation && N.C != NoValue)
        Pending.push_back(N.C);
    }
    return Register;
  };
  const auto IsSave = [&](const Statement &S, uint32_t Id) {
    return S.Kind == StatementKind::Store && S.Space == 0 &&
           Values.isStack(S.A) && Incoming(S.B, Id) &&
           !ReadBack(Values.stackOffset(S.A), S.Size);
  };
  // The integer registers, whole, in the first block.
  const BlockBody &Entry = Body->Blocks[Graph->Entry];
  for (uint32_t I = Entry.FirstStatement;
       I != Entry.FirstStatement + Entry.StatementCount; ++I) {
    const Statement &S = Body->Statements[I];
    if (!IsSave(S, Graph->Entry))
      continue;
    const ValueNode &Stored = Values.node(S.B);
    if (Stored.Kind == ValueKind::Entry &&
        S.Size == Registers.cellBytes(Stored.A) &&
        llvm::is_contained(Registers.IntegerArguments, Stored.A))
      Saves[I] = 1;
  }
  // The vector registers, in the block the first block's test of how many
  // of them the caller used leads to: nothing but their stores, with the
  // alignment the moves need.
  const llvm::ArrayRef<Statement> First = Body->statements(Entry);
  const Statement *Test = First.empty() ? nullptr : &First.back();
  const Block &G = Graph->Blocks[Graph->Entry];
  if (!Test || Test->Kind != StatementKind::Branch || Test->A == NoValue ||
      G.Taken == NoBlock || G.Next == NoBlock || G.Taken == G.Next ||
      Registers.IntegerResult == UINT32_MAX)
    return;
  // The count is the low byte of what the result register came in with.
  bool Counts = false;
  {
    llvm::SmallVector<Value, 8> Pending{Test->A};
    for (unsigned Seen = 0; !Pending.empty(); ++Seen) {
      const ValueNode &N = Values.node(Pending.pop_back_val());
      if (Seen > limits::kMaxCallTestNodes)
        return;
      if (N.Kind == ValueKind::Constant)
        continue;
      if (N.Kind == ValueKind::Entry) {
        if (N.A != Registers.IntegerResult || N.B != Graph->Entry ||
            Flow->writtenOnEntry(Graph->Entry, N.A))
          return;
        Counts = true;
        continue;
      }
      if (N.Kind != ValueKind::Operation)
        return;
      Pending.push_back(N.A);
      if (N.B != NoValue)
        Pending.push_back(N.B);
      if (N.C != NoValue)
        Pending.push_back(N.C);
    }
  }
  if (!Counts)
    return;
  for (const auto &[Stores, Joins] :
       {std::pair(G.Next, G.Taken), std::pair(G.Taken, G.Next)}) {
    const Block &Side = Graph->Blocks[Stores];
    if (Structure->OnlyFrom[Stores] != Graph->Entry || Side.CaseCount != 0 ||
        (Side.Taken != NoBlock && Side.Next != NoBlock) ||
        (Side.Taken != NoBlock ? Side.Taken : Side.Next) != Joins)
      continue;
    const BlockBody &B = Body->Blocks[Stores];
    bool Only = B.StatementCount != 0;
    for (uint32_t I = B.FirstStatement;
         I != B.FirstStatement + B.StatementCount && Only; ++I) {
      const Statement &S = Body->Statements[I];
      Only = IsSave(S, Stores) ||
             (S.Kind == StatementKind::Intrinsic &&
              static_cast<Intrinsic>(S.Target) == Intrinsic::RequireAligned);
    }
    if (!Only)
      continue;
    for (uint32_t I = B.FirstStatement;
         I != B.FirstStatement + B.StatementCount; ++I)
      Saves[I] = 1;
    return;
  }
}

void FunctionPrinter::findSaves(FunctionFlow &Fl) {
  const size_t Nodes = Values.size();
  Saves.assign(Body->Statements.size(), 0);
  // An access relative to a call can alias a saved register.
  if (!Body->Unknowns.empty())
    return;
  if (SlotBytes.empty() && !Registers.OnlyGivesValue)
    return;
  // What something reads: a statement, a register a later block reads,
  // or a value that is itself read.
  enum : uint8_t { ReadValue = 1, Followed = 2 };
  Used.assign(Nodes, 0);
  // Candidate saves: the one store to a slot, of a preserved register's
  // incoming value, and how wide it is: a floating register may be wider
  // than an address.
  struct SaveSlot {
    uint32_t Statement;
    unsigned Size;
    /// The cell every store to the slot saves, and whether more than one
    /// does, as a path that leaves early saves the register again.
    uint32_t Cell = UINT32_MAX;
    bool Several = false;
    /// It saves bytes of the cell, not all of it.
    bool Piece = false;
  };
  llvm::DenseMap<int64_t, SaveSlot> Slot;
  // The stores of a register's value where a path from the start may have
  // written the register, by statement, block, cell and slot: saves too
  // where every such write puts back what a save kept, as code that
  // restores registers before a join and saves them again on a way past it
  // to a call that does not return.
  struct Resave {
    uint32_t Statement;
    uint32_t Block;
    uint32_t Cell;
    int64_t Offset;
  };
  llvm::SmallVector<Resave, 8> Resaves;
  // And the slots the module's address is stored in, as wide as the cell
  // the convention keeps it in: with a slot nothing reads, every such
  // store only keeps the module register for a load the values already
  // answer.
  llvm::DenseMap<int64_t, bool> ModuleSlot;
  const auto KeepsModule = [&](const Statement &S) {
    return Registers.ModuleSave != UINT32_MAX && Body->Module != NoValue &&
           S.B == Body->Module &&
           S.Size == Registers.cellBytes(Registers.ModuleSave);
  };
  // A slot whose own address is a value, passed, returned, stored or
  // computed with, may be read where the text does not show. The address a
  // load or store goes to is no such value. A value made of one other and
  // constants, as a frame address offset or masked, points where that one
  // does; one made of two values, as a base and a variable index, points at
  // neither.
  llvm::SmallVector<int64_t, 8> Escaping;
  const auto Follow = [&](Value V) {
    while (V != NoValue) {
      // Whether the address escapes depends only on this value. Several
      // stores may share the whole chain leading to it.
      if (Used[V] & Followed)
        return;
      Used[V] |= Followed;
      const ValueNode &N = Values.node(V);
      if (N.Kind == ValueKind::Stack) {
        Escaping.push_back(Values.stackOffset(V));
        return;
      }
      if (N.Kind != ValueKind::Operation && N.Kind != ValueKind::Piece)
        return;
      Value Only = NoValue;
      for (const Value Operand :
           {N.A, N.B, N.Kind == ValueKind::Piece ? NoValue : N.C})
        if (Operand != NoValue && !Values.isConstant(Operand)) {
          if (Only != NoValue)
            return;
          Only = Operand;
        }
      V = Only;
    }
  };
  // A word gathered from the incoming values of flags, as PowerPC's mfcr
  // and mfocrf gather bits of the condition register, holds what they held
  // as a register's incoming value does: a store of it saves them.
  llvm::SmallVector<Value, 16> GatherWork;
  llvm::SmallDenseSet<Value, 32> GatherSeen;
  const auto GathersFlags = [&](Value V, uint32_t Id) {
    GatherWork.assign(1, V);
    GatherSeen.clear();
    bool Flag = false;
    for (unsigned Budget = limits::kMaxGatheredNodes; !GatherWork.empty();) {
      const Value X = GatherWork.pop_back_val();
      if (!GatherSeen.insert(X).second)
        continue;
      if (Budget-- == 0)
        return false;
      const ValueNode &N = Values.node(X);
      if (N.Kind == ValueKind::Constant)
        continue;
      if (N.Kind == ValueKind::Entry) {
        if (N.B != Id || N.A >= Registers.TruthValued.size() ||
            !Registers.TruthValued[N.A] || Flow->writtenOnEntry(Id, N.A))
          return false;
        Flag = true;
        continue;
      }
      // A word of 64-bit registers is stored as its low four bytes.
      if (N.Kind != ValueKind::Operation ||
          (N.Opcode != NdOp::INT_OR && N.Opcode != NdOp::INT_AND &&
           N.Opcode != NdOp::INT_ZEXT && N.Opcode != NdOp::INT_LEFT &&
           N.Opcode != NdOp::SUBBYTES))
        return false;
      for (const Value Operand : {N.A, N.B, N.C})
        if (Operand != NoValue)
          GatherWork.push_back(Operand);
    }
    return Flag;
  };
  // The cells of a register a call keeps are stored at once where the
  // register has several, as a vector register does, each with what the
  // function was entered with in it: the cell of the lowest bytes, or
  // UINT32_MAX where the value is another.
  const auto JoinedCells = [&](Value V, uint32_t Id) {
    uint32_t Lowest = UINT32_MAX;
    if (!Values.isOperation(V, NdOp::CONCAT))
      return Lowest;
    llvm::SmallVector<Value, 4> Parts{V};
    while (!Parts.empty()) {
      const Value Part = Parts.pop_back_val();
      if (Values.isOperation(Part, NdOp::CONCAT)) {
        Parts.push_back(Values.node(Part).A);
        Parts.push_back(Values.node(Part).B);
        continue;
      }
      const ValueNode &N = Values.node(Part);
      if (N.Kind != ValueKind::Entry || N.B != Id ||
          N.A == Registers.StackPointer || !Registers.CallPreserved[N.A] ||
          N.Size != Registers.cellBytes(N.A) || Flow->writtenOnEntry(Id, N.A))
        return UINT32_MAX;
      if (Lowest == UINT32_MAX)
        Lowest = N.A;
    }
    return Lowest;
  };
  for (uint32_t Id : Graph->Order) {
    const BlockBody &B = Body->Blocks[Id];
    for (uint32_t I = B.FirstStatement;
         I != B.FirstStatement + B.StatementCount; ++I) {
      const Statement &S = Body->Statements[I];
      if (S.Kind == StatementKind::Store && S.Space == 0 &&
          Values.isStack(S.A) &&
          !Body->keepsIncomingStore(Values.stackOffset(S.A))) {
        const ValueNode &Stored = Values.node(S.B);
        const uint32_t Joined = JoinedCells(S.B, Id);
        // The value every landing pad starts with in the register, which
        // the blocks only pads lead to carry, is what the unwinder put back,
        // as the block's own incoming value is where a path from a pad
        // reaches it.
        const bool FromPad = Stored.Kind == ValueKind::Entry &&
                             Stored.B != Id &&
                             Stored.B < Graph->Blocks.size() &&
                             Graph->Blocks[Stored.B].LandingPad &&
                             Graph->Blocks[Stored.B].PredCount == 0;
        // What a call must give back as it found it, and where a call
        // left the address it returns to; and, where frames are linked,
        // the stack pointer the function started with.
        // Bytes of a preserved register's incoming value, as the AVR
        // pushes a register pair's bytes one at a time.
        uint32_t PieceOf = UINT32_MAX;
        if (Stored.Kind == ValueKind::Operation &&
            Stored.Opcode == NdOp::SUBBYTES && Values.isConstant(Stored.B))
          if (const ValueNode &Of = Values.node(Stored.A);
              Of.Kind == ValueKind::Entry && Of.B == Id &&
              Values.constantBits(Stored.B) + S.Size <=
                  Registers.cellBytes(Of.A) &&
              Of.A != Registers.StackPointer && Registers.CallPreserved[Of.A] &&
              !Flow->writtenOnEntry(Id, Of.A))
            PieceOf = Of.A;
        const bool Incoming =
            (Stored.Kind == ValueKind::Entry && (Stored.B == Id || FromPad) &&
             S.Size == Registers.cellBytes(Stored.A) &&
             Stored.A != Registers.StackPointer &&
             (Registers.CallPreserved[Stored.A] ||
              Stored.A == Registers.LinkRegister) &&
             !Flow->writtenOnEntry(Stored.B, Stored.A)) ||
            PieceOf != UINT32_MAX || Joined != UINT32_MAX ||
            (Registers.LinksFrames && Stored.Kind == ValueKind::Stack &&
             Values.stackOffset(S.B) == 0 &&
             S.Size == Registers.AddressBytes) ||
            (Stored.Kind == ValueKind::Operation && GathersFlags(S.B, Id));
        if (KeepsModule(S)) {
          ModuleSlot.try_emplace(Values.stackOffset(S.A), true);
          continue;
        }
        const bool Again = Registers.KeepsPreservedRegisters && !Incoming &&
                           Stored.Kind == ValueKind::Entry && Stored.B == Id &&
                           S.Size == Registers.cellBytes(Stored.A) &&
                           Stored.A != Registers.StackPointer &&
                           Registers.CallPreserved[Stored.A];
        if (Again)
          Resaves.push_back({I, Id, Stored.A, Values.stackOffset(S.A)});
        const uint32_t Saved =
            PieceOf != UINT32_MAX  ? PieceOf
            : Joined != UINT32_MAX ? Joined
            : (Incoming || Again) && Stored.Kind == ValueKind::Entry
                ? Stored.A
                : UINT32_MAX;
        const auto [Known, New] = Slot.try_emplace(
            Values.stackOffset(S.A),
            SaveSlot{Incoming || Again ? I : NoStatement, S.Size, Saved, false,
                     PieceOf != UINT32_MAX});
        if (!New) {
          // A slot two stores save bytes of a register to is no save.
          SaveSlot &Save = Known->second;
          if (Saved != UINT32_MAX && Save.Statement != NoStatement &&
              Save.Cell == Saved && Save.Size == S.Size && !Save.Piece &&
              PieceOf == UINT32_MAX)
            Save.Several = true;
          else
            Save.Statement = NoStatement;
        }
        // The address is read as a slot; the value, when it is no save.
        if (!Incoming && !Again)
          Used[S.B] |= ReadValue;
        Follow(S.B);
        continue;
      }
      if (S.Kind == StatementKind::Store) {
        Flow->forEachUse(*Body, S, [&](Value V) { Used[V] |= ReadValue; });
        Follow(S.B);
        continue;
      }
      Flow->forEachUse(*Body, S, [&](Value V) {
        Used[V] |= ReadValue;
        Follow(V);
      });
    }
  }
  // Only a save or an intrinsic with an unused result can disappear here.
  if (!Registers.OnlyGivesValue && ModuleSlot.empty() &&
      llvm::none_of(Slot, [](const auto &S) {
        return S.second.Statement != NoStatement;
      }))
    return;
  llvm::sort(Escaping);
  // What the statements read: each round below adds what the blocks leave
  // live.
  for (uint8_t &Use : Used)
    Use &= ReadValue;
  std::vector<uint8_t> ReadByStatements;
  if (!Resaves.empty())
    ReadByStatements = Used;
  // A store in Resaves saves its register where every write of the
  // register on a path from where the function starts to the store is a
  // restore: a load of a slot that saves the register, or a write of what
  // the block was given. By block and cell of Resaves, as a bit: written
  // on some path by more than restores, where the block starts and ends.
  llvm::SmallVector<uint32_t, 4> ResavedCells;
  for (const Resave &R : Resaves)
    if (!llvm::is_contained(ResavedCells, R.Cell) && ResavedCells.size() < 64)
      ResavedCells.push_back(R.Cell);
  std::vector<uint64_t> ChangedIn, ChangedOut;
  const auto SavesCell = [&](int64_t Offset, uint32_t Cell) {
    const auto Known = Slot.find(Offset);
    return Known != Slot.end() && Known->second.Statement != NoStatement &&
           Known->second.Cell == Cell &&
           Known->second.Size == Registers.cellBytes(Cell);
  };
  llvm::SmallVector<uint32_t, 8> Accepted;
  // The slots the accepted saves store to and the restores load: another
  // round where one of them saves no register after all.
  llvm::SmallVector<int64_t, 8> Relied;
  // The slots that save a cell of Resaves, each a bit, and by block, those
  // a store saves to and those every path to where it starts saved to: a
  // load of a slot puts back what a save kept only where every path to it
  // saved there first, as a slot of the caller's arguments holds what the
  // caller put there.
  llvm::SmallVector<int64_t, 8> SavedSlots;
  std::vector<uint64_t> BlockSaves, SavedIn;
  // And each store to one, by block, slot and memory order: a load of the
  // slot under a later order of its block reads what the store put there.
  struct SlotStore {
    uint32_t Block;
    uint32_t Slot;
    uint32_t Order;
  };
  llvm::SmallVector<SlotStore, 16> SlotStores;
  // Where calls are all that raise into a landing pad, the unwinder enters
  // it with the frame of the call that threw: by pad, each call it covers,
  // by block and memory order.
  struct Thrower {
    uint32_t Pad;
    uint32_t Block;
    uint32_t Order;
  };
  llvm::SmallVector<Thrower, 16> Throwers;
  bool ThrowersKnown = false;
  const auto KnowThrowers = [&] {
    ThrowersKnown = true;
    if (!Function->LandingFromCallsOnly || Function->LandingRanges.empty())
      return;
    struct Call {
      va_t At;
      uint32_t Block;
      uint32_t Order;
    };
    llvm::SmallVector<Call, 32> Calls;
    for (uint32_t Id : Graph->Order)
      for (const Statement &S : Body->statements(Body->Blocks[Id]))
        if (S.Kind == StatementKind::Call)
          Calls.push_back({S.Address, Id, S.Order});
    llvm::sort(Calls, [](const Call &L, const Call &R) { return L.At < R.At; });
    for (uint32_t Id : Graph->Order) {
      const Block &Pad = Graph->Blocks[Id];
      if (!Pad.LandingPad || Pad.PredCount != 0)
        continue;
      const va_t At = Function->Instructions[Pad.First].Address;
      for (const ExploredFunction::LandingRange &Range :
           Function->LandingRanges)
        if (Range.Pad == At)
          for (auto It = llvm::lower_bound(
                   Calls, Range.Begin,
                   [](const Call &C, va_t A) { return C.At < A; });
               It != Calls.end() && It->At < Range.End; ++It)
            Throwers.push_back({Id, It->Block, It->Order});
    }
  };
  const auto SaveSlots = [&] {
    const size_t Blocks = Graph->Blocks.size();
    SavedSlots.clear();
    for (const auto &[Offset, Save] : Slot)
      if (Save.Statement != NoStatement &&
          llvm::is_contained(ResavedCells, Save.Cell))
        SavedSlots.push_back(Offset);
    llvm::sort(SavedSlots);
    if (SavedSlots.size() > 64)
      SavedSlots.resize(64);
    BlockSaves.assign(Blocks, 0);
    SlotStores.clear();
    for (uint32_t Id : Graph->Order)
      for (const Statement &S : Body->statements(Body->Blocks[Id]))
        if (S.Kind == StatementKind::Store && S.Space == 0 &&
            Values.isStack(S.A))
          if (const auto At =
                  llvm::lower_bound(SavedSlots, Values.stackOffset(S.A));
              At != SavedSlots.end() && *At == Values.stackOffset(S.A)) {
            const uint32_t K = static_cast<uint32_t>(At - SavedSlots.begin());
            BlockSaves[Id] |= uint64_t(1) << K;
            SlotStores.push_back({Id, K, S.Order});
          }
    if (!ThrowersKnown)
      KnowThrowers();
    // What a call saved to by the time it is made: what every path to its
    // block saved to, and its block's stores before it.
    const auto SavedAt = [&](const Thrower &Call) {
      uint64_t Saved = SavedIn[Call.Block];
      for (const SlotStore &Store : SlotStores)
        if (Store.Block == Call.Block && Store.Order < Call.Order)
          Saved |= uint64_t(1) << Store.Slot;
      return Saved;
    };
    // On every path: from all saved but where the function starts, and
    // where unwinding enters it what every call that raises into it saved
    // to, if it is known which those are.
    SavedIn.assign(Blocks, ~uint64_t(0));
    for (bool Changed = true; Changed;) {
      Changed = false;
      for (uint32_t Id : Graph->Order) {
        const llvm::ArrayRef<uint32_t> Preds = Graph->preds(Graph->Blocks[Id]);
        uint64_t In = Id == Graph->Entry || Preds.empty() ? 0 : ~uint64_t(0);
        for (uint32_t Pred : Preds)
          In &= SavedIn[Pred] | BlockSaves[Pred];
        if (Preds.empty() && Id != Graph->Entry &&
            llvm::any_of(Throwers,
                         [&](const Thrower &Call) { return Call.Pad == Id; })) {
          In = ~uint64_t(0);
          for (const Thrower &Call : Throwers)
            if (Call.Pad == Id)
              In &= SavedAt(Call);
        }
        if (In != SavedIn[Id]) {
          SavedIn[Id] = In;
          Changed = true;
        }
      }
    }
  };
  const auto Restores = [&](uint32_t Id, const ValueNode &N, uint32_t Cell) {
    if (N.Kind != ValueKind::Load || N.Aux != 0 || !Values.isStack(N.A) ||
        !SavesCell(Values.stackOffset(N.A), Cell))
      return false;
    const auto At = llvm::lower_bound(SavedSlots, Values.stackOffset(N.A));
    if (At == SavedSlots.end() || *At != Values.stackOffset(N.A))
      return false;
    const uint32_t K = static_cast<uint32_t>(At - SavedSlots.begin());
    return ((SavedIn[Id] >> K) & 1) ||
           llvm::any_of(SlotStores, [&](const SlotStore &Store) {
             return Store.Block == Id && Store.Slot == K && Store.Order < N.B;
           });
  };
  const auto AcceptResaves = [&] {
    const size_t Blocks = Graph->Blocks.size();
    // A cell no block puts back, by a load of a slot that saves it or with
    // what the block was given, is written by more than restores wherever a
    // path from the start writes it: none of its stores past a write saves
    // it, and nothing need follow the paths to them.
    uint64_t Restorable = 0;
    for (uint32_t Id : Graph->Order)
      for (const CellValue &Write : Body->outs(Body->Blocks[Id])) {
        const auto Cell = llvm::find(ResavedCells, Write.Cell);
        if (Cell == ResavedCells.end())
          continue;
        const ValueNode &N = Values.node(Write.V);
        if ((N.Kind == ValueKind::Entry && N.A == Write.Cell && N.B == Id) ||
            (N.Kind == ValueKind::Load && N.Aux == 0 && Values.isStack(N.A) &&
             SavesCell(Values.stackOffset(N.A), Write.Cell)))
          Restorable |= uint64_t(1) << (Cell - ResavedCells.begin());
      }
    for (const Resave &R : Resaves) {
      const auto Cell = llvm::find(ResavedCells, R.Cell);
      if (Cell == ResavedCells.end() ||
          !((Restorable >> (Cell - ResavedCells.begin())) & 1))
        if (const auto Known = Slot.find(R.Offset); Known != Slot.end())
          Known->second.Statement = NoStatement;
    }
    const bool Open = llvm::any_of(
        Resaves, [&](const Resave &R) { return SavesCell(R.Offset, R.Cell); });
    for (bool Rejected = Open; Rejected;) {
      SaveSlots();
      ChangedIn.assign(Blocks, 0);
      ChangedOut.assign(Blocks, 0);
      for (bool Changed = true; Changed;) {
        Changed = false;
        for (uint32_t Id : Graph->Order) {
          uint64_t In = 0;
          for (uint32_t Pred : Graph->preds(Graph->Blocks[Id]))
            In |= ChangedOut[Pred];
          uint64_t Out = In;
          for (const CellValue &Write : Body->outs(Body->Blocks[Id])) {
            const auto Cell = llvm::find(ResavedCells, Write.Cell);
            if (Cell == ResavedCells.end())
              continue;
            const uint64_t Bit = uint64_t(1) << (Cell - ResavedCells.begin());
            const ValueNode &N = Values.node(Write.V);
            if (N.Kind == ValueKind::Entry && N.A == Write.Cell && N.B == Id)
              continue;
            if (Restores(Id, N, Write.Cell))
              Out &= ~Bit;
            else
              Out |= Bit;
          }
          if (In != ChangedIn[Id] || Out != ChangedOut[Id]) {
            ChangedIn[Id] = In;
            ChangedOut[Id] = Out;
            Changed = true;
          }
        }
      }
      Rejected = false;
      for (const Resave &R : Resaves) {
        if (!SavesCell(R.Offset, R.Cell))
          continue;
        const auto Cell = llvm::find(ResavedCells, R.Cell);
        if (Cell == ResavedCells.end() ||
            ((ChangedIn[R.Block] >> (Cell - ResavedCells.begin())) & 1)) {
          Slot.find(R.Offset)->second.Statement = NoStatement;
          Rejected = true;
        }
      }
    }
    Accepted.clear();
    Relied.clear();
    for (const Resave &R : Resaves)
      if (SavesCell(R.Offset, R.Cell))
        Accepted.push_back(R.Statement);
      else
        Used[Body->Statements[R.Statement].B] = 1;
    for (const auto &[Offset, Save] : Slot)
      if (Save.Statement != NoStatement &&
          llvm::is_contained(ResavedCells, Save.Cell))
        Relied.push_back(Offset);
  };
  // An intrinsic that only gives a value says nothing where nothing reads
  // a result of it.
  const auto GivesOnlyValue = [&](uint32_t I) {
    const Statement &S = Body->Statements[I];
    return S.Kind == StatementKind::Intrinsic &&
           Registers.OnlyGivesValue(S.Target);
  };
  const unsigned Whole = Registers.AddressBytes;
  // Any read of such a slot, and any other store that reaches into it,
  // shows the stores to it.
  auto Shows = [&](int64_t Offset, unsigned Size) {
    for (int64_t At = Offset - int64_t(Whole - 1); At < Offset + int64_t(Size);
         ++At)
      if (const auto Known = ModuleSlot.find(At); Known != ModuleSlot.end())
        Known->second = false;
  };
  bool Revised = false;
  for (;;) {
    if (!Resaves.empty()) {
      Used = ReadByStatements;
      AcceptResaves();
      // A register a save reads is live only where something else reads it.
      if (Revised || !Accepted.empty()) {
        Fl.reviseLiveness(*Graph, *Body, Accepted);
        Revised = !Accepted.empty();
      }
    }
    for (uint32_t Id : Graph->Order)
      for (const CellValue &Out : Body->outs(Body->Blocks[Id]))
        if (Flow->liveOut(Id, Out.Cell))
          Used[Out.V] |= 1;
    // A value is made after its operands: last made first, each one that is
    // read passes that on to what it is computed from. A value nothing
    // reads, such as the masked address a return goes to, reads nothing.
    // All that is asked of the values here is whether one of the reads of a
    // slot is read itself, by a value made after it: the ones made before
    // the first such read need not be looked at.
    Value Lowest = static_cast<Value>(Nodes);
    if (Registers.OnlyGivesValue || !ModuleSlot.empty())
      Lowest = 1;
    else
      for (const auto &[Offset, Save] : Slot)
        if (Save.Statement != NoStatement)
          Lowest = std::min(Lowest, SlotBytes.find(Offset)->second.FirstLoad);
    for (Value V = static_cast<Value>(Nodes); V-- > Lowest;) {
      if (!Used[V])
        continue;
      const ValueNode &N = Values.node(V);
      switch (N.Kind) {
      case ValueKind::Load:
        // A live load uses the saved bytes. A restore whose value no one
        // reads is harmless when it reads exactly the saved slot.
        if (N.Aux == 0 && Values.isStack(N.A)) {
          const int64_t Offset = Values.stackOffset(N.A);
          if (const auto Known = Slot.find(Offset); Known != Slot.end())
            Known->second.Statement = NoStatement;
          if (!ModuleSlot.empty())
            Shows(Offset, N.Size);
        }
        Used[N.A] = 1;
        break;
      case ValueKind::Operation:
        Used[N.A] = Used[N.B] = Used[N.C] = 1;
        break;
      case ValueKind::Piece:
        Used[N.A] = Used[N.B] = 1;
        break;
      default:
        break;
      }
    }
    Used[NoValue] = 0;
    if (Registers.OnlyGivesValue) {
      for (uint32_t I = 0; I < Body->Statements.size(); ++I)
        if (GivesOnlyValue(I))
          Saves[I] = 1;
      for (Value V = 1; V < Nodes; ++V)
        if (const ValueNode &N = Values.node(V);
            Used[V] && N.Kind == ValueKind::Result &&
            N.A < Body->Statements.size() && GivesOnlyValue(N.A))
          Saves[N.A] = 0;
    }
    if (!ModuleSlot.empty())
      for (const Statement &S : Body->Statements)
        if (S.Kind == StatementKind::Store && S.Space == 0 &&
            Values.isStack(S.A) && !KeepsModule(S))
          Shows(Values.stackOffset(S.A), S.Size);
    // The frame layout already includes every load and store, even an
    // unread restore. A save must be the only use of exactly these bytes,
    // and no address inside the slot may escape.
    for (auto &[Offset, Save] : Slot) {
      if (Save.Statement == NoStatement)
        continue;
      const SlotUse &Use = SlotBytes.find(Offset)->second;
      const auto At = llvm::lower_bound(Escaping, Offset);
      if (Use.Overlaps || Use.Bytes != Save.Size ||
          (At != Escaping.end() &&
           uint64_t(*At) - uint64_t(Offset) < Save.Size))
        Save.Statement = NoStatement;
    }
    if (Resaves.empty() || llvm::all_of(Relied, [&](int64_t Offset) {
          return Slot.find(Offset)->second.Statement != NoStatement;
        }))
      break;
  }
  bool SavedMoreThanOnce = false;
  for (const auto &[Offset, Save] : Slot)
    if (Save.Statement != NoStatement) {
      Saves[Save.Statement] = 1;
      SavedMoreThanOnce |= Save.Several;
    }
  // The other saves of a slot more than one store saves the register to:
  // every store there is one, or the slot would be none.
  if (SavedMoreThanOnce)
    for (uint32_t I = 0; I < Body->Statements.size(); ++I) {
      const Statement &S = Body->Statements[I];
      if (S.Kind != StatementKind::Store || S.Space != 0 ||
          !Values.isStack(S.A) || KeepsModule(S))
        continue;
      const auto Known = Slot.find(Values.stackOffset(S.A));
      if (Known != Slot.end() && Known->second.Several &&
          Known->second.Statement != NoStatement)
        Saves[I] = 1;
    }
  if (!ModuleSlot.empty())
    for (uint32_t I = 0; I < Body->Statements.size(); ++I) {
      const Statement &S = Body->Statements[I];
      if (S.Kind == StatementKind::Store && S.Space == 0 &&
          Values.isStack(S.A) && KeepsModule(S) &&
          ModuleSlot.lookup(Values.stackOffset(S.A)))
        Saves[I] = 1;
    }
}

bool FunctionPrinter::returnsPointer() const {
  if (!Stated && Image.AArch64LinuxKernel && Flow->facts() &&
      ResultBytes == Registers.AddressBytes &&
      Flow->facts()->KernelPointerResults.contains(Function->Entry))
    return true;
  return Stated && Stated->Returns == StatedFunction::Result::Integer &&
         Stated->ResultPointer && Stated->ResultBytes == Registers.AddressBytes;
}

void FunctionPrinter::returnedInteger(Value Returned) {
  // The heading declares the result as wide as is stated, or as the bytes
  // the function wrote of the register, to which C cuts what a `return`
  // gives back.
  if (ResultBytes != 0) {
    returned(ResultBytes);
    const Value Low = lowPart(Returned, ResultBytes);
    if (ResultBytes == 4 && Values.isConstant(Low) &&
        Values.node(Low).Aux == ValueGraph::NotAddress &&
        static_cast<uint32_t>(Values.constantBits(Low)) > INT32_MAX &&
        Flow->facts() &&
        Flow->facts()->SignedKernelResults.contains(Function->Entry)) {
      Out->push_back('-');
      decimal(0u - static_cast<uint32_t>(Values.constantBits(Low)));
    } else if (returnsPointer())
      pointerValue(Low, Pointee::Nothing);
    else if (const ValueNode &L = Values.node(Low);
             L.Kind == ValueKind::Constant && L.Aux == ValueGraph::NotAddress &&
             L.Size > ResultBytes)
      literal(Values.constantBits(Low) &
              llvm::maskTrailingOnes<uint64_t>(ResultBytes * 8u));
    else
      numberOperand(Low, PrecLowest);
    return;
  }
  const ValueNode &N = Values.node(Returned);
  // A value of two registers is given back as wide as it is, though its
  // text be of a narrower type that C would widen as it should.
  // A pointer of C is given back as the number the heading says the
  // function returns.
  const unsigned Size = N.Size;
  const size_t At = Out->size();
  const Shown T = numberOperand(Returned, PrecLowest);
  if (Size > Registers.AddressBytes && T.Bytes < Size) {
    cast(At, Out->size(), Size, T.Ext == Extension::Sign, T);
    returned(Size);
    return;
  }
  // A register the function widened by the sign of a narrower value holds
  // more than that value's type says: the heading declares it whole.
  if (T.Bytes < Size && T.Ext == Extension::Sign)
    ReturnedSignBytes = std::max(ReturnedSignBytes, Size);
  // A register narrower than C's int, as an AVR pair, gives back no more
  // than it holds, whatever C widens its text to. Nor does a value widened
  // with zeros that has a name, though the name be as wide as the register.
  const unsigned Holds =
      N.Kind == ValueKind::Operation && N.Opcode == NdOp::INT_ZEXT
          ? naturalBytes(Values.node(N.A).Size)
          : Size;
  returned(std::min<unsigned>(T.Bytes, Holds));
}

void FunctionPrinter::returnTypeName(std::string &To) {
  if (returnsPointer()) {
    To.append("void *");
    return;
  }
  if (Stated && Stated->Returns == StatedFunction::Result::Integer) {
    typeName(To, Stated->ResultBytes, Stated->ResultSigned);
    return;
  }
  if (Stated && Stated->Returns == StatedFunction::Result::Floating) {
    To.append(floatTypeName(Stated->ResultBytes));
    return;
  }
  // A jump to another function hands back its full pair where the same
  // evidence as at a call establishes both halves.
  if (ReturnsCalled && Flow->facts() &&
      Flow->facts()->joinsResult(Function->Entry)) {
    typeName(To, 2 * Registers.cellBytes(Registers.IntegerResult),
             /*Signed=*/false);
    return;
  }
  // A jump to another function hands back a register of what that one
  // returns, whose type this function's text does not say: as much of it as
  // is known to be a result. Where the function returns floating numbers
  // otherwise, and nothing else, that one does too.
  unsigned Called = 0;
  if (ReturnsCalled && !ReturnedFloatBytes &&
      Registers.IntegerResult != UINT32_MAX)
    Called = ResultBytes ? ResultBytes
                         : Registers.cellBytes(Registers.IntegerResult);
  const unsigned Bytes = std::max(ReturnedBytes, Called);
  // Unsigned as wide as the register, as every call of the function is read:
  // C converts a narrower signed return to it by its sign.
  if (Bytes != 0 || ReturnedSignBytes != 0) {
    const unsigned Size = std::max(Bytes, ReturnedSignBytes);
    const bool Signed =
        Size == 4 && Flow->facts() &&
        Flow->facts()->SignedKernelResults.contains(Function->Entry);
    typeName(To, Size, Signed);
  } else if (ReturnedFloatBytes != 0)
    To.append(floatTypeName(ReturnedFloatBytes));
  else {
    PrintedVoid = true;
    To.append("void");
  }
}

void FunctionPrinter::narrowParameters() {
  // What the body reads of each, and what the destinations it passes one
  // on to read of it.
  ParameterReader.start(*Graph, *Body, *Flow, /*Settled=*/true, NamedTransfers);
  NarrowedFrom.clear();
  ParameterReader.widths(Saves, CellFloat, ParameterBytes, &NarrowedFrom);
  // As the heading may come to say something else of a register it does
  // not list: what the text reads of each, for whoever checks it against
  // what the function's callers were told.
  for (unsigned P = 0; P < kParameterFacts; ++P) {
    const uint32_t Cell = P < Registers.IntegerArguments.size()
                              ? Registers.IntegerArguments[P]
                              : UINT32_MAX;
    BytesRead[P] = Cell == UINT32_MAX ? 0
                   : Cell < CellFloat.size() && CellFloat[Cell]
                       ? NoBytesRead
                       : ParameterBytes[Cell];
  }
}

void FunctionPrinter::stateStackParameters(const ArgumentShape &Told) {
  // A compiler can fetch a narrow scalar as a word and discard the
  // padding later. Every read must discard it, and the word must have
  // no other use as storage.
  const unsigned Word = Registers.stackWord();
  llvm::ArrayRef<uint64_t> Read;
  for (unsigned K = 0; K < Told.Stack; ++K) {
    const unsigned Bytes = stackArgumentBytes(Told, K, Word);
    if (Bytes >= Word || stackWordSkipped(Told, K))
      continue;
    const unsigned Inset = statedStackInset(Registers, *Stated, K, Bytes);
    if (!Inset)
      continue;
    const int64_t At = Registers.StackArgumentsAtEntry + int64_t(K) * Word;
    const auto Slot = SlotBytes.find(At);
    if (Slot == SlotBytes.end())
      continue;
    auto &Use = Slot->second;
    if (Use.Overlaps || Use.Span || Use.Stored || Use.Bytes != Word ||
        Use.FirstLoad == UINT32_MAX)
      continue;
    if (Read.empty()) {
      Read = Flow->stackLoadBytes(*Graph, *Body);
      if (Read.empty())
        return;
    }
    Use.ArgumentInset = static_cast<uint8_t>(Inset);
  }
  if (Read.empty())
    return;
  for (Value V = 1; V < Values.size(); ++V) {
    const auto &N = Values.node(V);
    if (N.Kind != ValueKind::Load || N.Aux || !Values.isStack(N.A))
      continue;
    auto &Use = SlotBytes.find(Values.stackOffset(N.A))->second;
    if (Use.ArgumentInset &&
        (!Read[V] || (Read[V] >> (Word - Use.ArgumentInset)) ||
         (V < FloatOf.size() && FloatOf[V])))
      Use.ArgumentInset = 0;
  }
}

void FunctionPrinter::stateParameters(const ArgumentShape &Told) {
  if (Told.Stack && !Registers.LittleEndian)
    stateStackParameters(Told);
  for (unsigned P = 0; P < Registers.IntegerArguments.size() &&
                       P < Told.Integers && P < Told.RegisterBytes.size();
       ++P) {
    if ((Told.Skipped >> P) & 1)
      continue;
    const uint32_t Cell = Registers.IntegerArguments[P];
    const unsigned Width = Registers.cellBytes(Cell);
    const unsigned Read = ParameterBytes[Cell] ? ParameterBytes[Cell] : Width;
    unsigned Bytes = Told.RegisterBytes[P] ? Told.RegisterBytes[P] : Width;
    // The text may read more of the register than the argument has: where
    // the caller extends a narrower one, and where the register is given
    // other values, which are one variable with it.
    if (Bytes < Read) {
      if (Bytes < Registers.ExtendedArgumentBytes ||
          ParameterReader.assigns(Cell))
        Bytes = Read;
      else if (Image.AArch64LinuxKernel && Image.Arch == Arch::AArch64 &&
               !NamedTransfers.empty() && Image.BytePatchRanges.empty() &&
               Function->Gaps.empty() && !Body->ConditionalStack &&
               !Body->UnverifiedReturn && !Body->StoppedAtGap) {
        bool WiderCall;
        ParameterReader.usesOnlyLowBytes(Cell, Bytes, &WiderCall);
        if (WiderCall)
          Bytes = Read;
      }
    }
    ParameterBytes[Cell] = static_cast<uint8_t>(Bytes < Width ? Bytes : 0);
  }
}

GivenFacts FunctionPrinter::givenFacts() const {
  return Flow->facts() ? Flow->facts()->Given.lookup(Function->Entry)
                       : GivenFacts();
}

void FunctionPrinter::narrowGivenParameters(uint32_t Listed) {
  const GivenFacts Given = givenFacts();
  for (unsigned P = 0;
       P < Registers.IntegerArguments.size() && P < kParameterFacts; ++P) {
    const uint32_t Cell = Registers.IntegerArguments[P];
    const unsigned Bytes = (Given.Bytes >> P) & 1    ? 1
                           : (Given.Halves >> P) & 1 ? 2
                                                     : 0;
    const unsigned Read =
        ParameterBytes[Cell] ? ParameterBytes[Cell] : Registers.cellBytes(Cell);
    // The register is one variable with every other value the text gives it,
    // and so is the slot the function keeps it in, which it reads whole.
    if (Bytes == 0 || Bytes >= Read || !((Listed >> P) & 1) ||
        (Cell < CellFloat.size() && CellFloat[Cell]) ||
        registerPointee(Cell) != Pointee::None ||
        llvm::is_contained(llvm::make_first_range(Homes), Cell) ||
        ParameterReader.assigns(Cell))
      continue;
    ParameterBytes[Cell] = static_cast<uint8_t>(Bytes);
  }
}

void FunctionPrinter::findParameterHomes(uint32_t Listed) {
  const uint32_t Entry = Graph->Entry;
  if (Entry == NoBlock || Graph->Blocks[Entry].PredCount != 0 ||
      !Body->Unknowns.empty())
    return;
  const BlockBody &B = Body->Blocks[Entry];
  const uint32_t Begin = B.FirstStatement, End = Begin + B.StatementCount;
  // Whether \p S, a statement of the entry block, names a value that reads
  // the register of \p Bit as the block was entered with it.
  const auto Names = [&](const Statement &S, uint64_t Bit) {
    if (S.Kind == StatementKind::Call || S.Kind == StatementKind::TailCall ||
        S.Kind == StatementKind::RunsInto ||
        (S.Kind == StatementKind::ComputedJump && S.Jump == JumpKind::Tail)) {
      // What a transfer lists is asked only where an operand reads it.
      uint64_t Any = Flow->leaves(S.A);
      for (Value X : Body->operands(S))
        Any |= Flow->leaves(X);
      if (!(Any & Bit))
        return false;
    }
    bool Found = false;
    Flow->forEachUse(
        *Body, S, [&](Value X) { Found |= (Flow->leaves(X) & Bit) != 0; },
        /*Written=*/true);
    return Found;
  };
  // The stores a function compiled without optimization starts with keep
  // each parameter in a slot of the frame, and everything after reads and
  // writes the slot: the slot is the parameter, and the store says nothing
  // the heading does not. Homed has a bit for each argument position that
  // has its slot.
  uint32_t Homed = 0;
  for (uint32_t I = Begin; I != End; ++I) {
    const Statement &S = Body->Statements[I];
    // A store the text leaves out anyway, as of a word a call takes from
    // the frame, keeps no parameter.
    if (Saves[I] || S.Kind != StatementKind::Store || S.Space != 0 ||
        !Values.isStack(S.A) || Flow->storesUnread(I))
      continue;
    const int64_t Offset = Values.stackOffset(S.A);
    const ValueNode &Stored = Values.node(S.B);
    // The whole register, or the low bytes the heading declares.
    const ValueNode *Whole = &Stored;
    if (Stored.Kind == ValueKind::Operation &&
        Stored.Opcode == NdOp::SUBBYTES &&
        Values.asConstant(Stored.B) == std::optional<uint64_t>(0))
      Whole = &Values.node(Stored.A);
    if (Offset >= 0 || Whole->Kind != ValueKind::Entry || Whole->B != Entry)
      continue;
    const uint32_t Cell = Whole->A;
    const auto *Position = llvm::find(Registers.IntegerArguments, Cell);
    if (Position == Registers.IntegerArguments.end())
      continue;
    const unsigned P =
        static_cast<unsigned>(Position - Registers.IntegerArguments.begin());
    const unsigned Width =
        ParameterBytes[Cell] ? ParameterBytes[Cell] : Registers.cellBytes(Cell);
    const unsigned Index = Flow->indexOf(Cell);
    const auto Slot = SlotBytes.find(Offset);
    if (P >= 32 || !((Listed >> P) & 1) || ((Homed >> P) & 1) || Index >= 64 ||
        S.Size != Width || Stored.Size != Width || Slot == SlotBytes.end() ||
        Slot->second.Bytes != Width || Slot->second.Overlaps ||
        Slot->second.Inside || Slot->second.Array || Slot->second.Home ||
        // Nothing reads the slot before the parameter is in it: memory
        // orders count up from the entry block's first.
        Slot->second.FirstRead <= S.Order ||
        (Cell < CellFloat.size() && CellFloat[Cell]))
      continue;
    const uint64_t Bit = uint64_t(1) << Index;
    // The register carries nothing from block to block under its name.
    if (llvm::any_of(Graph->Order,
                     [&](uint32_t Id) { return Flow->liveOut(Id, Cell); }))
      continue;
    // What reads the register itself, rather than the slot, reads the
    // parameter only while the slot still holds it: up to the first
    // statement that changes memory and is no store to another slot of the
    // frame, which reads what it does before it changes anything.
    uint32_t Last = I + 1;
    for (; Last != End; ++Last) {
      const Statement &Next = Body->Statements[Last];
      if (Saves[Last] || !Next.ChangesMemory)
        continue;
      if (!(Next.Kind == StatementKind::Store && Next.Space == 0 &&
            Values.isStack(Next.A)))
        break;
      const int64_t At = Values.stackOffset(Next.A);
      if (At < Offset + int64_t(Width) && Offset < At + int64_t(Next.Size))
        break;
    }
    bool Later = false;
    for (uint32_t K = Last == End ? End : Last + 1; K != End && !Later; ++K)
      Later = !Saves[K] && Names(Body->Statements[K], Bit);
    // The registers the block leaves for later ones are assigned where it
    // ends.
    if (Last != End)
      for (const CellValue &Left : Body->outs(B))
        Later |= Flow->liveOut(Entry, Left.Cell) &&
                 (Flow->leaves(Left.V) & Bit) != 0;
    if (Later)
      continue;
    Slot->second.Home = Cell + 1;
    Homes.emplace_back(Cell, Offset);
    Homed |= uint32_t(1) << P;
    Saves[I] = 1;
  }
}

void FunctionPrinter::refuseTop(uint32_t Index) {
  const LoopTest &Top = LoopTests[Index];
  TopState[Index] = TopRefused;
  ExitOf[Top.Head] = NoBlock;
  if (Top.Guard != NoBlock && GuardsLeftOut[Top.Guard] == Index + 1)
    GuardsLeftOut[Top.Guard] = 0;
  TopsRefused = true;
}

bool FunctionPrinter::leavesOutGuard(const LoopTest &Top,
                                     uint32_t Other) const {
  if (Other == NoBlock)
    return false;
  // The block between the test and the loop only gives registers values,
  // none computed from memory the test may have kept it from.
  bool Seen = false;
  if (Top.Enters != NoBlock) {
    const BlockBody &B = Body->Blocks[Top.Enters];
    for (uint32_t I = B.FirstStatement;
         I != B.FirstStatement + B.StatementCount; ++I)
      if (!Saves[I])
        return false;
    for (const CellValue &Out : Body->outs(B)) {
      if (!Flow->liveOut(Top.Enters, Out.Cell))
        continue;
      if (!readsNothingGuarded(Out.V))
        return false;
      Seen |= Flow->liveIn(Other, Out.Cell);
    }
  }
  const Block &Latch = Graph->Blocks[Top.Latch];
  const uint32_t Exit = Top.Fails ? Latch.Taken : Latch.Next;
  // The way past the loop and the way out of it each only return, and
  // return one value.
  if (Top.OneReturn)
    return onlyReturns(Other) && onlyReturns(Exit);
  // Or they join, with the registers read from there on holding the same
  // either way.
  if (Top.Joins != NoBlock)
    return true;
  // Or the way past the loop comes, through blocks that write nothing, to
  // where leaving the loop leads, and reads nothing the block between
  // gave a value.
  const auto Lands = [&](uint32_t Id) {
    for (unsigned Step = 0;
         Step < limits::kMaxPassedBlocks && Forward[Id] != NoBlock; ++Step)
      Id = Forward[Id];
    return Id;
  };
  return !Seen && Lands(Other) == Lands(Exit);
}

bool FunctionPrinter::readsNothingGuarded(Value Root) const {
  llvm::SmallVector<Value, 8> Work{Root};
  for (unsigned Seen = 0; !Work.empty(); ++Seen) {
    if (Seen == limits::kMaxLoopTestNodes)
      return false;
    const ValueNode &N = Values.node(Work.pop_back_val());
    switch (N.Kind) {
    case ValueKind::Constant:
    case ValueKind::Entry:
      break;
    case ValueKind::Load:
      // A slot of the frame or a place in the image is there to read
      // whatever a test decided.
      if (!Values.isStack(N.A) && !Values.isConstant(N.A))
        return false;
      break;
    case ValueKind::Operation:
      switch (N.Opcode) {
      case NdOp::INT_DIV:
      case NdOp::INT_SDIV:
      case NdOp::INT_REM:
      case NdOp::INT_SREM:
        return false;
      default:
        break;
      }
      Work.push_back(N.A);
      if (N.B != NoValue)
        Work.push_back(N.B);
      if (N.C != NoValue)
        Work.push_back(N.C);
      break;
    default:
      return false;
    }
  }
  return true;
}

bool FunctionPrinter::testAtTopOf(uint32_t Latch) const {
  const uint32_t Head = Structure->Loop[Latch];
  return Head != NoBlock && TestsAtTop[Head] != 0 &&
         LoopTests[TestsAtTop[Head] - 1].Latch == Latch;
}

const LoopTest *FunctionPrinter::loopTest(uint32_t Head) const {
  const auto Known = llvm::find_if(
      LoopTests, [&](const LoopTest &T) { return T.Head == Head; });
  return Known == LoopTests.end() ? nullptr : &*Known;
}

const LoopTest *FunctionPrinter::testAtTop(uint32_t Head,
                                           uint32_t Latch) const {
  const LoopTest *Known = loopTest(Head);
  if (!Known || Known->Latch != Latch)
    return nullptr;
  // The registers the test names are read from where the head starts on,
  // so every block that leads to the head gives each a value. The text
  // reads one as a whole number, no wider than its heading declares it.
  const auto Reads = [&](const ValueNode &N, unsigned Bytes) {
    return !(N.A < CellFloat.size() && CellFloat[N.A]) &&
           !(N.A < ParameterBytes.size() && ParameterBytes[N.A] &&
             Bytes > ParameterBytes[N.A]);
  };
  // Each with how many of its low bytes the test takes.
  llvm::SmallVector<std::pair<Value, unsigned>, 16> Work{
      {Known->Test, Values.node(Known->Test).Size}};
  while (!Work.empty()) {
    const auto [V, Low] = Work.pop_back_val();
    const ValueNode &N = Values.node(V);
    switch (N.Kind) {
    case ValueKind::Constant:
      break;
    case ValueKind::Entry:
      if (!Reads(N, Low))
        return nullptr;
      break;
    case ValueKind::Operation: {
      const bool Cuts = N.Opcode == NdOp::SUBBYTES &&
                        Values.asConstant(N.B) == std::optional<uint64_t>(0);
      const bool Sum = Low < N.Size && ValueGraph::lowOfLow(N.Opcode);
      for (const Value X : {N.A, N.B, N.C})
        if (X != NoValue)
          Work.emplace_back(X,
                            Cuts && X == N.A ? N.Size
                            : Sum && !(N.Opcode == NdOp::INT_LEFT && X == N.B)
                                ? std::max(Low, 4u)
                                : Values.node(X).Size);
      break;
    }
    default:
      return nullptr;
    }
  }
  return Known;
}

const StatedArgument *FunctionPrinter::kernelParameter(uint32_t Cell) const {
  if (!Stated || !Image.AArch64LinuxKernel)
    return nullptr;
  for (const auto &Arg : Stated->Arguments) {
    uint32_t Register;
    unsigned Within;
    if (Arg.In == StatedArgument::Place::IntegerRegister &&
        Registers.locate(Arg.At, Register, Within) && !Within &&
        Register == Cell)
      return &Arg;
  }
  return nullptr;
}

void FunctionPrinter::findPointers(
    uint32_t Listed, const CalleeFacts *Prototype,
    llvm::SmallVectorImpl<uint32_t> &IncomingPointers) {
  if (Graph->Entry == NoBlock)
    return;
  // The parameters as wide as an address, each with the slot the function
  // keeps it in and what was seen of it.
  enum : uint8_t {
    Byte = ParameterFact::ReadsByte,
    Other = ParameterFact::ReadsOther,
    String = ParameterFact::IsString,
    Based = ParameterFact::IsBase,
    Indexed = ParameterFact::IsIndex,
    Anything = ParameterFact::IsPointer,
  };
  using Wide = ParameterReads::Candidate;
  llvm::SmallVector<Wide, 8> Candidates;
  for (unsigned P = 0; P < Registers.IntegerArguments.size() && P < 32; ++P) {
    const uint32_t Cell = Registers.IntegerArguments[P];
    // An unused register listed only for its position says nothing.
    // A declared pointer still has an incoming type. The ordinary
    // checks for reassignment and use as an index apply to it below.
    const bool Pointer = Prototype && Prototype->Stated &&
                         P < kParameterFacts &&
                         (Prototype->Parameters[P].Uses & Anything);
    if (!((Listed >> P) & 1) ||
        Registers.cellBytes(Cell) != Registers.AddressBytes ||
        (Cell < CellFloat.size() && CellFloat[Cell]) ||
        (!Pointer && !Flow->liveIn(Graph->Entry, Cell)))
      continue;
    // Kernels also use unsigned long for a numeric address. A dereference
    // in the body does not override an explicit integer parameter.
    if (const auto *Arg = kernelParameter(Cell); Arg && !Arg->Pointer)
      continue;
    Wide W{Cell, 0, false, 0};
    if (Pointer)
      W.Seen |= Anything;
    for (const auto &[Kept, Offset] : Homes)
      if (Kept == Cell) {
        W.Home = Offset;
        W.Kept = true;
      }
    Candidates.push_back(W);
  }
  // And the slots of the function's own frame as wide as an address that
  // the text gives values: every read and write of one of that width, none
  // of another slot reaching into it, and one store at least that is no
  // register the function saves for its caller.
  const size_t Parameters = Candidates.size();
  for (const uint32_t I : SlotStores) {
    if (Saves[I])
      continue;
    const Statement &S = Body->Statements[I];
    const int64_t Offset = Values.stackOffset(S.A);
    const auto Use = SlotBytes.find(Offset);
    if (Offset >= 0 || Use == SlotBytes.end() || Use->second.Home ||
        Use->second.Inside || Use->second.Array || Use->second.Overlaps ||
        Use->second.Bytes != Registers.AddressBytes)
      continue;
    uint32_t &Index = Use->second.CandidateIndex;
    if (Index == UINT32_MAX) {
      Index = static_cast<uint32_t>(Candidates.size() - Parameters);
      Candidates.push_back({ParameterReads::NoCell, Offset, true, 0});
    }
    // A slot given a string of the image holds a pointer to its characters.
    if (Values.asConstant(S.B) && !stringOf(S.B).empty())
      Candidates[Parameters + Index].Seen |= String;
  }
  if (Candidates.empty())
    return;
  ParameterReader.start(*Graph, *Body, *Flow, /*Settled=*/true, NamedTransfers);
  // The slots are looked at apart: what the text names as one is a read of
  // it or a value stored in it, which nothing else is.
  const auto Slots = llvm::MutableArrayRef(Candidates).drop_front(Parameters);
  const auto Home = [&](int64_t Offset) -> Wide * {
    const auto At = SlotBytes.find(Offset);
    if (At == SlotBytes.end() || At->second.CandidateIndex == UINT32_MAX)
      return nullptr;
    return &Slots[At->second.CandidateIndex];
  };
  ParameterReader.slots(Slots, Home, Dereferences, SlotStores, Saves);
  // An address as wide as the integers C computes with says nothing of
  // what holds it: such code keeps the addresses of devices in integers.
  // Only a wider one that memory is read at is taken for a pointer to a
  // record.
  const bool Records = Registers.AddressBytes > 4;
  // Every access through an address counted from one such variable says
  // what it points to, a byte or something else, and so does what each
  // destination it is passed on to does with it: a routine of the C
  // library that takes a string there, by its own declaration, or a
  // function of the image, by its body.
  ParameterReader.pointers(
      llvm::MutableArrayRef(Candidates).take_front(Parameters), Dereferences,
      Reads, ReadsMemory, Saves, Records);
  // Of one the function shows nothing of, its callers may.
  const uint8_t Given = givenFacts().Strings;
  for (Wide &W : llvm::MutableArrayRef(Candidates).take_front(Parameters)) {
    const unsigned P = llvm::find(Registers.IntegerArguments, W.Cell) -
                       Registers.IntegerArguments.begin();
    if ((W.Seen & (Byte | Other | String | Indexed | Anything)) ||
        P >= kParameterFacts)
      continue;
    if ((Given >> P) & 1)
      W.Seen |= String;
  }
  // A constant is one value with every other use of its number, and none is
  // floating by itself.
  for (const ParameterReads::Element &Each : ParameterReader.elements())
    if (Each.Data < FloatOf.size() && FloatOf[Each.Data])
      Each.Of->Floating = true;
  // A register the text assigns another value stays a number; one it only
  // moves, by other values added or taken, is the pointer it was, and a
  // parameter kept in a slot is assigned as the pointer it is.
  const auto Assigns = [&](uint32_t Cell) {
    return ParameterReader.reassigns(Cell);
  };
  // What memory is read or written at, itself or a number of bytes from
  // it, and not only by the byte, points to a record of which nothing else
  // is known.
  const auto Record = [&](const Wide &W) {
    return Records && (W.Seen & Other) && (W.Seen & Based) &&
           !(W.Seen & Indexed);
  };
  // So is one a routine of the C library takes as a pointer, to anything, or
  // to a string where the function also reaches other than bytes through it.
  const auto Taken = [&](const Wide &W) {
    return !(W.Seen & Indexed) &&
           ((W.Seen & Anything) || ((W.Seen & Other) && (W.Seen & String)));
  };
  // What the function reads and writes through one is all of one width, each
  // time at what it points to or whole elements of that width on: it is an
  // array of such numbers, or one. But a word as wide as an address, where
  // it is no floating number, lies there as the first field of a record
  // does, and so do several beside each other: only elements counted to tell
  // an array of them.
  const auto Numbers = [&](const Wide &W) {
    if (W.Element == Wide::Unlike || (W.Seen & (Byte | String)) ||
        (!W.Array && (W.Beside || W.Further ||
                      (W.Element == Registers.AddressBytes && !W.Floating))))
      return Pointee::None;
    switch (W.Element) {
    case 2:
      return Pointee::Integer2;
    case 4:
      return W.Floating ? Pointee::Float4 : Pointee::Integer4;
    case 8:
      return W.Floating ? Pointee::Float8 : Pointee::Integer8;
    default:
      return Pointee::None;
    }
  };
  // One only bytes are read through, or that a routine takes as a string,
  // points to bytes; one a record is reached through points to that, and to
  // the one the headers of a library name where one of its routines says.
  const CallFacts *Known = Flow->facts();
  const auto PointsTo = [&](const Wide &W) {
    // An index is a number whatever else is read through it.
    if (W.Seen & Indexed)
      return Pointee::None;
    if (Known)
      if (const RecordName Of = W.record(Known->Records); namesRecord(Of))
        return recordPointee(Of);
    const Pointee To = !(W.Seen & Other) && (W.Seen & (Byte | String))
                           ? Pointee::Byte
                           : Numbers(W);
    if (To != Pointee::None) {
      // A uniform access width can describe the first member alone.
      // Keep the receiver opaque and cast only the memory access.
      if (const auto *Arg = kernelParameter(W.Cell); Arg && Arg->RecordPointer)
        return Pointee::Nothing;
      return To;
    }
    return Record(W) || Taken(W) ? Pointee::Nothing : Pointee::None;
  };
  llvm::SmallVector<Pointee, 8> Points;
  for (size_t K = 0; K != Candidates.size(); ++K) {
    const Wide &W = Candidates[K];
    Pointee To = PointsTo(W);
    if (To != Pointee::None && !W.Kept && Assigns(W.Cell)) {
      if (W.DirectAccess && Record(W) && !Stated && Image.AArch64LinuxKernel &&
          Image.Arch == Arch::AArch64 && Image.BytePatchRanges.empty() &&
          Function->Gaps.empty() && !(Prototype && Prototype->Declared) &&
          !Body->UnverifiedReturn && !Body->ConditionalStack &&
          !Body->StoppedAtGap && W.Cell < ParameterBytes.size() &&
          !ParameterBytes[W.Cell]) {
        // Only the incoming value is a base address. Keep the register
        // available as an integer for the unrelated value written later.
        IncomingPointers.push_back(W.Cell);
      }
      To = Pointee::None;
    }
    Points.push_back(To);
    if (To != Pointee::None)
      declarePointer(W, To);
  }
  findPointersToPointers(Candidates, Points);
  findGivenPointers(Slots);
}

void FunctionPrinter::declarePointer(const ParameterReads::Candidate &W,
                                     Pointee To) {
  const Pointee Word = wordPointee(To);
  ElementWidths |= elementBytes(To) | elementBytes(Word);
  PointersToPointers |= Word != Pointee::None;
  if (W.Kept) {
    SlotBytes.find(W.Home)->second.Points = To;
    SlotPointers = true;
  }
  if (W.Cell == ParameterReads::NoCell)
    return;
  for (auto &[Cell, Of] : RegisterPointers)
    if (Cell == W.Cell) {
      Of = To;
      return;
    }
  RegisterPointers.emplace_back(W.Cell, To);
  if (!W.Kept)
    PointerRegisters.push_back(W.Cell);
}

void FunctionPrinter::findPointersToPointers(
    llvm::ArrayRef<ParameterReads::Candidate> Candidates,
    llvm::ArrayRef<Pointee> Points) {
  using Wide = ParameterReads::Candidate;
  // The words one points to are what the function does with them: those it
  // reads there, and those it writes, which are what the variable or the
  // constant is that it writes.
  const auto MayBe = [&](const Wide &W) {
    const Pointee To = Points[&W - Candidates.begin()];
    return W.mayPointToWords(Registers.AddressBytes) &&
           (To == Pointee::Nothing || To == Pointee::Integer4 ||
            To == Pointee::Integer8 ||
            // A register of 32 bits memory is read at is told no pointer by
            // that alone.
            (To == Pointee::None && Registers.AddressBytes == 4 &&
             !(W.Seen & ParameterFact::IsIndex) &&
             (W.Kept || !ParameterReader.reassigns(W.Cell))));
  };
  const auto Uses = [](Pointee To) -> uint8_t {
    return To == Pointee::None   ? 0
           : To == Pointee::Byte ? ParameterFact::IsString
                                 : ParameterFact::IsPointer;
  };
  llvm::SmallVector<Wide, 8> Words(Candidates.size(),
                                   Wide{ParameterReads::NoCell, 0, true, 0});
  bool Any = ParameterReader.words(
      Candidates, Words, MayBe,
      [&](Value V) -> uint8_t {
        if (Values.asConstant(V))
          return stringOf(V).empty() ? 0 : ParameterFact::IsString;
        if (Values.isStack(V))
          return ParameterFact::IsPointer;
        return Uses(pointee(V)) | ParameterReader.givenResult(V);
      },
      Dereferences, Saves);
  // One given to a variable is what that is.
  if (Any)
    for (const uint32_t I : SlotStores)
      if (const Statement &S = Body->Statements[I]; !Saves[I])
        if (Wide *Word = ParameterReader.word(S.B))
          if (const auto Slot = SlotBytes.find(Values.stackOffset(S.A));
              Slot != SlotBytes.end())
            Word->Seen |= Uses(Slot->second.Points);
  // And one in what a destination takes, what that does with it.
  for (size_t K = 0; K != Candidates.size(); ++K) {
    Words[K].Seen |= Candidates[K].Words;
    Any |= Candidates[K].Words != 0;
  }
  if (!Any)
    return;
  for (size_t K = 0; K != Candidates.size(); ++K) {
    const Wide &W = Candidates[K];
    const uint8_t Seen = Words[K].Seen;
    if (!MayBe(W))
      continue;
    Pointee To = Pointee::None;
    if (!(Seen & (ParameterFact::ReadsOther | ParameterFact::IsIndex)) &&
        (Seen & (ParameterFact::ReadsByte | ParameterFact::IsString)))
      To = Pointee::Strings;
    else if (W.Array && !(Seen & ParameterFact::IsIndex) &&
             (Seen & (ParameterFact::IsPointer | ParameterFact::IsBase)))
      To = Pointee::Pointers;
    if (To != Pointee::None)
      declarePointer(W, To);
  }
}

void FunctionPrinter::findGivenPointers(
    llvm::ArrayRef<ParameterReads::Candidate> Slots) {
  using Wide = ParameterReads::Candidate;
  const auto Points = [&](const Wide &W) -> Pointee {
    return SlotBytes.find(W.Home)->second.Points;
  };
  // Whether what is done with the slot leaves open what it points to.
  const auto IsOpen = [&](const Wide &W) {
    if (W.Seen & ParameterFact::IsIndex)
      return false;
    const Pointee To = Points(W);
    return To == Pointee::None || To == Pointee::Nothing;
  };
  if ((RegisterPointers.empty() && !SlotPointers) ||
      llvm::none_of(Slots, IsOpen))
    return;
  // Every value stored in one of them, by value: one stored in two is the same
  // address in either.
  struct Store {
    Value V;
    uint32_t In;
    bool operator==(const Store &) const = default;
  };
  llvm::SmallVector<Store, 16> Stores;
  for (const uint32_t I : SlotStores)
    if (const Statement &S = Body->Statements[I]; !Saves[I])
      if (const uint32_t K =
              SlotBytes.find(Values.stackOffset(S.A))->second.CandidateIndex;
          K != UINT32_MAX)
        Stores.push_back({S.B, K});
  const auto Before = [](const Store &A, const Store &B) {
    return std::tie(A.V, A.In) < std::tie(B.V, B.In);
  };
  llvm::sort(Stores, Before);
  Stores.erase(std::unique(Stores.begin(), Stores.end()), Stores.end());
  // What V points to by what else it is than what the slot In holds.
  llvm::SmallVector<Store, 16> Sources;
  const auto Known = [&](Value V, uint32_t In) {
    auto At = llvm::lower_bound(
        Sources, V, [](const Store &S, Value X) { return S.V < X; });
    if (At != Sources.end() && At->V == V && At->In == In)
      ++At;
    if (At != Sources.end() && At->V == V)
      return Points(Slots[At->In]);
    return readPointee(V);
  };
  // What the address V stored in the slot In points to: nothing said by the
  // null pointer, and by what the slot itself held, moved; and none for a value
  // that may be no address, or one of something else.
  const auto Given = [&](Value V, uint32_t In) -> std::optional<Pointee> {
    if (const std::optional<uint64_t> Address = Values.asConstant(V)) {
      if (*Address == 0)
        return Pointee::None;
      if (stringOf(V).empty())
        return std::nullopt;
      return Pointee::Byte;
    }
    if (const RecordName Of = ParameterReader.givenRecord(V); namesRecord(Of))
      return recordPointee(Of);
    if (const uint8_t Result = ParameterReader.givenResult(V))
      return Result & ParameterFact::IsString ? Pointee::Byte
                                              : Pointee::Nothing;
    if (const Pointee To = Known(V, In); To != Pointee::None)
      return To;
    const ValueNode &Sum = Values.node(V);
    if (Sum.Kind != ValueKind::Operation || Sum.Opcode != NdOp::INT_ADD ||
        Sum.B == NoValue)
      return std::nullopt;
    const std::pair<Value, Value> Orders[] = {{Sum.A, Sum.B}, {Sum.B, Sum.A}};
    for (const auto &[Base, Beside] : Orders) {
      if (Known(Beside, In) != Pointee::None)
        continue;
      const ValueNode &N = Values.node(Base);
      if ((N.Kind == ValueKind::Load && N.Aux == 0 && Values.isStack(N.A) &&
           Values.stackOffset(N.A) == Slots[In].Home) ||
          llvm::binary_search(Stores, Store{Base, In}, Before))
        return Pointee::None;
      const Pointee To = Known(Base, In);
      if (To == Pointee::None)
        continue;
      if (To == Pointee::Byte || To == Pointee::Nothing)
        return To;
      // What lies in a record or behind it is told nothing of.
      if (isRecord(To))
        return Pointee::Nothing;
      const std::optional<ElementAddress> At = elementAddress(
          Values, V,
          [&, Base = Base](Value X) {
            return X == Base ? elementBytes(To) : 0;
          },
          [](Value) { return false; });
      if (At)
        return To;
    }
    return std::nullopt;
  };
  // Whether what is done with the slot lets it point to that.
  const auto MayPoint = [&](const Wide &W, Pointee To) {
    if (To == Pointee::Nothing)
      return true;
    if (To == Pointee::Byte)
      return !(W.Seen & ParameterFact::ReadsOther);
    if (isRecord(To))
      return W.Record != RecordName::Several && Flow->facts() &&
             !Wide::contradicts(Flow->facts()->Records, recordOf(To), W.Seen,
                                W.Extent);
    return !(W.Seen & (ParameterFact::ReadsByte | ParameterFact::IsString)) &&
           (W.Element == 0 || W.Element == elementBytes(To));
  };
  // What each was given: a pointer to anything is what another one is.
  struct Says {
    Pointee To = Pointee::None;
    bool Else = false;
  };
  llvm::SmallVector<Says, 8> Told;
  for (unsigned Moves = 0; Moves != limits::kMaxPointerMoves; ++Moves) {
    Told.assign(Slots.size(), Says());
    // Each round can name more pointers, but none changes while we ask
    // what was stored. The first source of each value suffices unless
    // it is the slot itself, in which case the second is the first other.
    Sources.clear();
    for (const Store &S : Stores)
      if (Points(Slots[S.In]) != Pointee::None &&
          (Sources.size() < 2 || Sources[Sources.size() - 2].V != S.V))
        Sources.push_back(S);
    for (const Store &S : Stores) {
      Says &Of = Told[S.In];
      if (Of.Else)
        continue;
      const std::optional<Pointee> To = Given(S.V, S.In);
      if (!To ||
          (*To != Pointee::None && *To != Pointee::Nothing &&
           Of.To != Pointee::None && Of.To != Pointee::Nothing && Of.To != *To))
        Of.Else = true;
      else if (Of.To == Pointee::None || Of.To == Pointee::Nothing)
        Of.To = *To == Pointee::None ? Of.To : *To;
    }
    bool Any = false;
    for (size_t K = 0; K != Slots.size(); ++K) {
      if (Told[K].Else || Told[K].To == Pointee::None || !IsOpen(Slots[K]) ||
          Told[K].To == Points(Slots[K]) || !MayPoint(Slots[K], Told[K].To))
        continue;
      declarePointer(Slots[K], Told[K].To);
      Any = true;
    }
    if (!Any)
      return;
  }
}

namespace {

// A signed ceiling and three signed tests of the same sum pin the
// interpretation of both operands and of the selected value. A sign test
// of the result alone is also common in unsigned range checks.
bool returnsClampedSum(const ValueGraph &Values, const RegisterModel &Registers,
                       Value Result) {
  const auto &Select = Values.node(Result);
  if (!Values.isOperation(Result, NdOp::SELECT) || Select.Size != 8 ||
      Values.asConstant(Select.B) != INT64_MAX ||
      !Values.isOperation(Select.C, NdOp::INT_ADD) ||
      !Values.isOperation(Select.A, NdOp::BOOL_OR))
    return false;
  const auto &Sum = Values.node(Select.C);
  const auto IsInput = [&](Value V, unsigned I) {
    const auto &N = Values.node(V);
    return N.Kind == ValueKind::Entry && N.Size == 8 &&
           N.A == Registers.IntegerArguments[I];
  };
  if (Sum.Size != 8 || !((IsInput(Sum.A, 0) && IsInput(Sum.B, 1)) ||
                         (IsInput(Sum.B, 0) && IsInput(Sum.A, 1))))
    return false;
  const auto &Or = Values.node(Select.A);
  Value Pair = Or.A, Last = Or.B;
  if (!Values.isOperation(Pair, NdOp::BOOL_OR)) {
    std::swap(Pair, Last);
    if (!Values.isOperation(Pair, NdOp::BOOL_OR))
      return false;
  }
  unsigned Tested = 0;
  for (Value V : {Values.node(Pair).A, Values.node(Pair).B, Last}) {
    const auto &Test = Values.node(V);
    if (!Values.isOperation(V, NdOp::INT_SLESS) || Test.A != Select.C)
      return false;
    if (Test.B == Sum.A)
      Tested |= 1;
    else if (Test.B == Sum.B)
      Tested |= 2;
    else if (Values.asConstant(Test.B) == 0)
      Tested |= 4;
  }
  return Tested == 7;
}

} // namespace

void FunctionPrinter::print(const ExploredFunction &F, const FunctionGraph &G,
                            const FunctionBody &B, FunctionFlow &Fl,
                            const FunctionStructure &St, llvm::StringRef Name,
                            std::string &Text,
                            const llvm::DenseSet<va_t> *Empty) {
  EmptyResults = Empty;
  PrintedVoid = false;
  ValueResultReads.clear();
  Function = &F;
  Graph = &G;
  Body = &B;
  Flow = &Fl;
  Structure = &St;
  Out = &Text;
  nameVectors();
  Temps = 0;
  BitTemps.clear();
  VoidResultReads.clear();
  Homes.clear();
  RegisterPointers.clear();
  PointerRegisters.clear();
  SlotPointers = false;
  PointersToPointers = false;
  ElementWidths = 0;
  Held.clear();
  FrameAsked = FrameUnasked;
  FrameComputed = 0;
  FrameStores.assign(B.Statements.size(), NoFrameStore);

  const size_t Nodes = Values.size();
  MarkedIn.assign(Nodes, 0);
  Uses.assign(Nodes, 0);
  LastOrder.assign(Nodes, 0);
  TempOf.assign(Nodes, 0);
  Needs.assign(Nodes, 0);
  PreparedIn.assign(Nodes, 0);
  Depth.assign(Nodes, 0);
  Reads.assign(Nodes, 0);
  SignedSeen.assign(Nodes, 0);
  SignedSlotRead = false;
  StoredIn.clear();
  NamedAtEnd.clear();
  Stamp = 0;
  // Which values contain a read of memory, and how wide each frame slot
  // is read and written.
  SlotBytes.clear();
  ObjectsNamed.clear();
  Dereferences.clear();
  auto Slot = [&](Value Address, unsigned Size) -> SlotUse * {
    if (!Values.isStack(Address))
      return nullptr;
    const auto [Known, New] =
        SlotBytes.try_emplace(Values.stackOffset(Address));
    SlotUse &Use = Known->second;
    if (New)
      Use.Bytes = static_cast<uint8_t>(Size);
    else if (Use.Bytes != Size)
      Use.Bytes = 0;
    Use.Widest = std::max(Use.Widest, static_cast<uint8_t>(Size));
    return &Use;
  };
  const ValueNode *const Node = Values.nodes().data();
  uint8_t *const Read = Reads.data();
  uint8_t Computed = 0;
  for (Value V = 1; V < Nodes; ++V) {
    const ValueNode &N = Node[V];
    switch (N.Kind) {
    case ValueKind::Load:
      Read[V] = ReadsMemory;
      if (N.Aux == 0) {
        if (SlotUse *Use = Slot(N.A, N.Size)) {
          Use->FirstRead = std::min(Use->FirstRead, N.B);
          Use->FirstValue = std::min(Use->FirstValue, V);
          Use->FirstLoad = std::min(Use->FirstLoad, V);
        } else
          Dereferences.push_back({N.A, V, N.Size, /*Written=*/false});
      }
      break;
    case ValueKind::Stack:
      Read[V] = IsFrameAddress;
      break;
    case ValueKind::Operation: {
      const uint8_t Of = Read[N.A] | Read[N.B] | Read[N.C];
      Read[V] = Of & ReadsMemory;
      Computed |= Of;
      // The values a signed comparison, division, extension or shift reads
      // as a number, for slotSignedness().
      if (const unsigned Signed = signedOperands(N.Opcode);
          Signed && N.A != NoValue) {
        signedRead(N.A);
        if (Signed == 2 && N.B != NoValue)
          signedRead(N.B);
      }
      break;
    }
    case ValueKind::Piece: {
      const uint8_t Of = Read[N.A] | Read[N.B];
      Read[V] = Of & ReadsMemory;
      Computed |= Of;
      break;
    }
    default:
      break;
    }
  }
  FrameComputed |= Computed;
  NamedTransfers.clear();
  SlotStores.clear();
  for (const Statement &S : B.Statements)
    if (S.Kind == StatementKind::Store) {
      FrameComputed |= Reads[S.B];
      if (S.Space != 0)
        continue;
      if (SlotUse *Use = Slot(S.A, S.Size)) {
        Use->Stored |= !Flow->storesUnread(&S - B.Statements.data());
        // The slots each value is stored in whole: the text may read the
        // value as the slot it was just stored in.
        if (Values.node(S.B).Size == S.Size) {
          const int64_t Offset = Values.stackOffset(S.A);
          StoredIn.emplace_back(S.B, Offset);
          SignedSeen[S.B] |= SeenStored;
          Use->FirstValue = std::min(Use->FirstValue, S.B);
          if (Offset < 0 && (SignedSeen[S.B] & SeenSigned)) {
            Use->SignedRead = true;
            SignedSlotRead = true;
          }
        }
        FrameStores[&S - B.Statements.data()] = FrameStore;
        if (S.Size == Registers.AddressBytes)
          SlotStores.push_back(static_cast<uint32_t>(&S - B.Statements.data()));
      } else {
        Dereferences.push_back(
            {S.A, S.B, static_cast<uint8_t>(S.Size), /*Written=*/true});
        if (const Value Base = frameByteIndex(Values, S).first) {
          if (SlotUse *Buffer = Slot(Base, 1))
            Buffer->Span = std::max(Buffer->Span, S.IndexedFrameBytes);
        }
      }
    } else if (S.isNamedTransfer() && S.Block < G.Blocks.size() &&
               G.Blocks[S.Block].OrderIndex != NoBlock) {
      // The calls and jumps to named destinations, for what the function
      // does with its parameters.
      NamedTransfers.push_back(static_cast<uint32_t>(&S - B.Statements.data()));
    }
  // Slots of the frame that overlap are one thing the text names once: a
  // slot inside a wider one that starts where they do, as a word of a
  // double stored whole and passed on as words, is part of that one; slots
  // that overlap otherwise, as a frame's words used for one call's
  // arguments and another's, are bytes of one array.
  {
    llvm::SmallVector<std::pair<int64_t, SlotUse *>, 32> Offsets;
    for (auto &[Offset, Use] : SlotBytes)
      Offsets.emplace_back(Offset, &Use);
    llvm::sort(Offsets, llvm::less_first());
    // A constant index of a byte store can reach a later slot even if
    // the individual byte reads and writes do not overlap.
    const auto Width = [](const SlotUse &Use) {
      return std::max<unsigned>(Use.Widest, Use.Span);
    };
    // A save can overlap an incoming argument, even across offset zero.
    // Carry the furthest reach of all earlier accesses, so a wide slot
    // covers every narrower one inside it. Adjacent slots stay separate.
    unsigned Reach = 0;
    for (size_t K = 1; K < Offsets.size(); ++K) {
      const auto [Previous, Before] = Offsets[K - 1];
      const auto [Offset, Use] = Offsets[K];
      const uint64_t Gap = uint64_t(Offset) - uint64_t(Previous);
      Reach = std::max(Reach, Width(*Before));
      if (Gap < Reach) {
        Use->Overlaps = Before->Overlaps = true;
        Reach -= static_cast<unsigned>(Gap);
      } else {
        Reach = 0;
      }
    }
    // Only locals share names in the text.
    while (!Offsets.empty() && Offsets.back().first >= 0)
      Offsets.pop_back();
    size_t First = 0;
    int64_t End = INT64_MIN;
    const auto Close = [&](size_t Last) {
      if (Last == First || (Last - First == 1 && !Offsets[First].second->Span))
        return;
      const int64_t Start = Offsets[First].first;
      SlotUse &Head = *Offsets[First].second;
      const bool Holds = !Head.Span && Start + Head.Widest == End;
      if (!Holds)
        Head.Span = static_cast<uint32_t>(End - Start);
      for (size_t K = First; K != Last; ++K) {
        SlotUse &Use = *Offsets[K].second;
        Use.Container = Start;
        Use.Inside = Holds && K != First;
        Use.Array = !Holds;
      }
    };
    for (size_t K = 0; K != Offsets.size(); ++K) {
      const int64_t Offset = Offsets[K].first;
      const int64_t Ends = Offset + Width(*Offsets[K].second);
      if (Offset >= End) {
        Close(K);
        First = K;
        End = Ends;
      } else {
        End = std::max(End, Ends);
      }
    }
    Close(Offsets.size());
  }

  findSaves(Fl);
  const CalleeFacts *Known =
      Fl.facts() ? Fl.facts()->find(F.Entry, false) : nullptr;
  Stated = Known ? Known->Stated : nullptr;
  if (Known && Known->Variadic)
    findArgumentSaves();
  ResultBytes = Flow->resultBytes();
  findProtector();
  findEnds();
  floatTypes();
  findReturnFormat();
  SignedParameters.clear();
  narrowParameters();
  if (Stated)
    stateParameters(Known->Arguments);
  // The argument cells it reads as passed, or passes on to a callee that
  // does.
  const SPUArguments Incoming = Image.Arch == Arch::SPU && !F.ShowEntryRegisters
                                    ? spuArguments(Fl, G.Entry)
                                    : SPUArguments{};
  const bool Wider = Incoming.needsWiderSignature(Registers);
  ArgumentShape Takes = Fl.parameters(G);
  bool Variadic = false;
  bool Unprototyped = false;
  if (Known) {
    Variadic = Known->Variadic;
    // What its callers were told, and what the text reads beside that, which
    // they are told of next. A prototype says all it takes, whatever else
    // its body reads.
    const ArgumentShape Reads = Takes;
    Takes = Known->Arguments;
    if (!Known->Declared)
      refineArguments(Registers, Takes, Reads);
  } else if (F.ShowEntryRegisters || Fl.facts()) {
    // A listing without a closed summary can show register reads, but
    // callers were given no fixed prototype for this entry.
    Unprototyped = !Wider;
    Takes = {};
  }
  // The integer argument registers the heading lists, by position: the
  // ones a function with a variable argument list names, or the ones it
  // takes but those its callers leave out.
  uint32_t Listed = 0;
  if (Variadic) {
    Listed = lowWords(Known->Arguments.Integers) &
             ~uint32_t(Known->Arguments.Skipped);
  } else {
    Listed = (Takes.Integers < 32 ? (uint32_t(1) << Takes.Integers) - 1
                                  : ~uint32_t(0)) &
             ~uint32_t(Takes.Skipped);
  }
  // This inference is local to the text of a complete leaf. It must not
  // overwrite a stated type or change what callers pass to the function.
  const bool ClampedSum =
      Image.AArch64LinuxKernel && Image.Arch == Arch::AArch64 && !Stated &&
      !(Known && Known->Declared) && !F.TakesStackInput && !Variadic &&
      Image.BytePatchRanges.empty() && F.Gaps.empty() && !B.UnverifiedReturn &&
      !B.ConditionalStack && !B.StoppedAtGap && G.Blocks.size() == 1 &&
      Takes.Integers == 2 && Listed == 3 && !Takes.Floats && !Takes.Stack &&
      !Takes.ResultAddress && B.Statements.size() == 1 &&
      B.Statements.front().Kind == StatementKind::Return &&
      Fl.returnsInteger(B.Statements.front()) &&
      returnsClampedSum(Values, Registers, B.operands(B.Statements.front())[0]);
  findParameterHomes(Listed);
  llvm::SmallVector<uint32_t, 4> IncomingPointers;
  findPointers(Listed, Known, IncomingPointers);
  if (!Stated)
    narrowGivenParameters(Listed);
  // The blocks that write nothing and go on to one block: no statement of
  // theirs is written, no register they change is read later, and one way
  // leads on.
  Forward.assign(G.Blocks.size(), NoBlock);
  for (uint32_t Id : G.Order) {
    const Block &Shape = G.Blocks[Id];
    const BlockBody &Block = B.Blocks[Id];
    if (endOf(Id) || Shape.ExceptionEntry || St.HeadsLoop[Id] ||
        Shape.CaseCount != 0)
      continue;
    bool Writes = false;
    for (uint32_t I = Block.FirstStatement;
         I != Block.FirstStatement + Block.StatementCount && !Writes; ++I)
      Writes = !Saves[I];
    for (const CellValue &Out : B.outs(Block))
      Writes |= Fl.liveOut(Id, Out.Cell);
    for (uint32_t Call : Block.ResultOf)
      Writes |= Call != NoStatement;
    if (Writes)
      continue;
    Forward[Id] = onward(Id);
  }
  // Without text first, to learn which blocks a goto names and which
  // nothing reaches once the blocks that only return are written where
  // they are jumped to: those are not written, which may leave others
  // unreached. Then for real.
  Dead.assign(G.Blocks.size(), 0);
  GuardsLeftOut.assign(G.Blocks.size(), 0);
  ExitOf.assign(G.Blocks.size(), NoBlock);
  TopState.assign(LoopTests.size(), TopUndecided);
  // What no walk changes is settled first: a test the text cannot read
  // where the head starts opens no loop, nor one whose test before the
  // loop has to stay. The other tests before loops go unwritten from the
  // first walk on.
  for (uint32_t Index = 0; Index < LoopTests.size(); ++Index) {
    const LoopTest &Top = LoopTests[Index];
    if (!testAtTop(Top.Head, Top.Latch)) {
      TopState[Index] = TopRefused;
    } else if (Top.Guard != NoBlock) {
      const Block &Asks = G.Blocks[Top.Guard];
      const uint32_t To = Top.Enters != NoBlock ? Top.Enters : Top.Head;
      if (!GuardsLeftOut[Top.Guard] &&
          leavesOutGuard(Top, Asks.Taken == To ? Asks.Next : Asks.Taken)) {
        TopState[Index] = TopApplied;
        GuardsLeftOut[Top.Guard] = Index + 1;
      } else {
        TopState[Index] = TopRefused;
      }
    }
  }
  // What the slots the text declares are read as, now that it is settled
  // which of them it declares as integers.
  slotSignedness(G, B, Fl);
  Dry = true;
  for (unsigned Round = 0;; ++Round) {
    NeedsLabel.assign(G.Blocks.size(), 0);
    TestsAtTop.assign(G.Blocks.size(), 0);
    GuardsStood.assign(G.Blocks.size(), 0);
    TopsWanted.clear();
    TopsRefused = false;
    walk();
    bool Changed = false;
    for (uint32_t Id : G.Order)
      if (Sequenced[Id] && !NeedsLabel[Id] && !FallenInto[Id] && !Dead[Id]) {
        Dead[Id] = 1;
        Changed = true;
      }
    // A loop made ready whose way out is not written as a `break` leads on
    // to where its test leaves it from the next walk on, while rounds
    // remain. One made ready that does not open with its test otherwise,
    // or whose test before it was written after all, is made as it was,
    // for good: the walk that follows is the text's.
    const bool Last = Round >= limits::kMaxUnreachedRounds;
    for (uint32_t Index = 0; Index < LoopTests.size(); ++Index) {
      const LoopTest &Top = LoopTests[Index];
      if (TopState[Index] == TopRefused)
        continue;
      const bool Stood = Top.Guard == NoBlock || GuardsStood[Top.Guard];
      if (TestsAtTop[Top.Head] == Index + 1 && Stood)
        continue;
      if (Stood && !Last && ExitOf[Top.Head] == NoBlock &&
          llvm::is_contained(TopsWanted, Index)) {
        const Block &Latch = G.Blocks[Top.Latch];
        TopState[Index] = TopApplied;
        ExitOf[Top.Head] = Top.Fails ? Latch.Taken : Latch.Next;
        Changed = true;
      } else if (TopState[Index] == TopApplied) {
        refuseTop(Index);
      }
    }
    // What nothing reached while a loop was made ready may be reached
    // again.
    if (TopsRefused)
      std::fill(Dead.begin(), Dead.end(), 0);
    if (!TopsRefused && (!Changed || Last))
      break;
  }
  Dry = false;
  if (Image.Arch == Arch::SPU)
    CellNamed.resize(Registers.CellCount);
  std::fill(CellNamed.begin(), CellNamed.end(), 0);
  CellAssigned.assign(Registers.CellCount, 0);
  CellTaken.assign(Registers.CellCount, 0);
  TakenInPart.clear();
  Text.append("// 0x");
  hex(F.Entry);
  Text.push_back('\n');
  // The type it returns goes here once its returns are written.
  const size_t NameStart = Text.size();
  ReturnedBytes = ReturnedFloatBytes = ReturnedSignBytes = 0;
  ReturnsCalled = false;
  Text.append(Name);
  Text.push_back('(');
  bool First = true;
  // The usual integer-only path needs no float tables. A return switch
  // also needs to know whether its selector was actually named here.
  if (Parameters.empty() &&
      G.Blocks.size() >= ::neverd::limits::kMinCompareTreeTargets &&
      G.Blocks.size() <= ::neverd::limits::kMaxCompareTreeBlocks)
    Parameters.resize(Registers.CellCount);
  // A machine cell can be reused as a counter or hold a later call's
  // result. Keep its integer representation in the body without losing
  // the incoming type the kernel states at the call boundary.
  struct SplitParameter {
    uint32_t Cell;
    unsigned Bytes;
    unsigned InputBytes;
    bool SignedHome = false;
  };
  llvm::SmallVector<SplitParameter, 4> SplitInputs;
  std::vector<uint8_t> InputWidths;
  const auto InputName = [&](uint32_t Cell) {
    Text.append("in_");
    Text.append(registerName(Cell));
  };
  constexpr StatedArgument SignedWord{
      StatedArgument::Place::IntegerRegister, 8, 0, {}, false, true};
  auto Parameter = [&](uint32_t Cell) {
    const auto *Source = ClampedSum ? &SignedWord : kernelParameter(Cell);
    if (Cell < Parameters.size())
      Parameters[Cell] = 1;
    if (Cell < CellTaken.size())
      CellTaken[Cell] = 1;
    if (!First)
      Text.append(", ");
    First = false;
    const bool HasHome =
        llvm::is_contained(llvm::make_first_range(Homes), Cell);
    bool AsBits = false;
    // What a call passes in a vector register is its first part, however the
    // function has the register.
    if (Registers.holdsVector(Cell)) {
      type(VectorFile::PartBytes);
      Text.push_back(' ');
      Text.append(firstPartName(Cell));
      TakenInPart.push_back(Cell);
      return;
    }
    const Pointee To = registerPointee(Cell);
    if (F.TakesStackInput && Cell == Registers.StackCellBegin)
      Text.append(floatTypeName(Registers.cellBytes(Cell)));
    else if (Cell < CellFloat.size() && CellFloat[Cell])
      Text.append(floatTypeName(CellFloat[Cell]));
    else if (To != Pointee::None)
      Text.append(pointerType(To));
    else if ((Source && Source->Pointer &&
              Source->Bytes == Registers.AddressBytes &&
              Registers.cellBytes(Cell) == Registers.AddressBytes &&
              Cell < ParameterBytes.size() && !ParameterBytes[Cell]) ||
             (!Source && llvm::is_contained(IncomingPointers, Cell))) {
      Text.append("void *");
      AsBits = true;
      SplitInputs.push_back(
          {Cell, Registers.AddressBytes, Registers.AddressBytes});
    } else {
      const unsigned Bytes =
          Cell < ParameterBytes.size() && ParameterBytes[Cell]
              ? ParameterBytes[Cell]
              : Registers.cellBytes(Cell);
      // A parameter kept in a slot the text declares signed is declared
      // signed, as that slot.
      bool Signed = false;
      if (HasHome) {
        for (const auto &[Kept, Offset] : Homes)
          if (Kept == Cell)
            if (const auto Use = SlotBytes.find(Offset);
                Use != SlotBytes.end() && Use->second.Bytes == Bytes)
              Signed = signedSlot(Offset, Use->second);
        // The slot's later reads may use the opposite sign. Keep those
        // operations in their original type and convert the input once.
        if (Source && !Source->Pointer && Source->Bytes == Bytes &&
            Source->Signed != Signed) {
          SplitInputs.push_back({Cell, Bytes, Bytes, Signed});
          AsBits = true;
          Signed = Source->Signed;
        }
      } else if (Source && !Source->Pointer && Source->Bytes &&
                 Source->Bytes < Bytes) {
        // Only split off a narrower argument when every use reachable
        // with the incoming value fits. A high-half read on even one
        // predecessor must keep the wider input.
        if (InputWidths.empty())
          ParameterReader.widths(Saves, CellFloat, InputWidths, nullptr,
                                 nullptr, nullptr, /*IncomingOnly=*/true);
        if ((InputWidths[Cell] && InputWidths[Cell] <= Source->Bytes) ||
            (F.Gaps.empty() && !Body->UnverifiedReturn &&
             !Body->ConditionalStack &&
             ParameterReader.usesOnlyLowBytes(Cell, Source->Bytes))) {
          Signed = Source->Signed;
          AsBits = true;
          SplitInputs.push_back({Cell, Bytes, Source->Bytes});
        }
      } else if (Source && Source->Signed && Source->Bytes == Bytes) {
        Signed = true;
        if (ParameterReader.assigns(Cell)) {
          AsBits = true;
          SplitInputs.push_back({Cell, Bytes, Source->Bytes});
        } else
          SignedParameters.push_back(Cell);
      }
      type(AsBits ? Source->Bytes : Bytes, Signed);
    }
    if (Text.back() != '*' && Text.back() != ' ')
      Text.push_back(' ');
    if (AsBits)
      InputName(Cell);
    else
      cellName(Cell);
    // Keep a machine cell's name when it is overwritten or kept on the
    // stack. The source parameter describes only its incoming value.
    if (Source && !Source->Name.empty() && Source->Name != registerName(Cell) &&
        llvm::all_of(Source->Name,
                     [](char C) { return llvm::isAlnum(C) || C == '_'; })) {
      Text.append(" /* ");
      Text.append(Source->Name.data(), Source->Name.size());
      Text.append(" */");
    }
    // The slot's name says where the function keeps the parameter; the
    // register it arrives in follows.
    if (HasHome) {
      Text.append(" /* ");
      Text.append(registerName(Cell));
      Text.append(" */");
    }
  };
  // The address its result goes to comes first.
  if (Takes.ResultAddress)
    Parameter(Registers.ResultAddress);
  // A function with a variable argument list names the ones its facts
  // count, then the variable ones. Where words on the stack are named too,
  // they come first.
  if (Wider) {
    for (unsigned I = 0; I < Incoming.Count; ++I) {
      const uint32_t Cell = SPUArguments::firstWord(I);
      if (!Incoming.Packed.test(I)) {
        Parameter(Cell);
        continue;
      }
      if (!First)
        Text.append(", ");
      First = false;
      Text.append("unsigned __int128 ");
      Text.append(registerName(Cell));
      Text.append("_in");
    }
  } else
    forEachRegisterArgument(Registers, Variadic ? Known->Arguments : Takes,
                            [&](bool Floating, unsigned I) {
                              Parameter(Floating
                                            ? Registers.FloatArguments[I]
                                            : Registers.IntegerArguments[I]);
                            });
  if (Variadic && Known->Arguments.Stack == 0)
    Text.append(First ? "..." : ", ...");
  if (F.TakesStackInput)
    Parameter(Registers.StackCellBegin);
  // The words it is passed on the stack, each named as the slot it is
  // read from: the first lies right above the address the call returns
  // to.
  if (Known) {
    const unsigned Word = Registers.stackWord();
    for (unsigned K = 0; K < Known->Arguments.Stack; ++K) {
      // A word it does not take is no parameter.
      if (stackWordSkipped(Known->Arguments, K))
        continue;
      if (!First)
        Text.append(", ");
      First = false;
      int64_t At = int64_t(K) * Word + Registers.StackArgumentsAtEntry;
      unsigned Bytes = stackArgumentBytes(Known->Arguments, K, Word);
      if (Stated && Bytes < Word && !Registers.LittleEndian) {
        const unsigned Inset = statedStackInset(Registers, *Stated, K, Bytes);
        // A read before a right-aligned parameter needs the whole
        // containing word, including the bytes the declaration omits.
        for (unsigned Byte = 0; Byte < Inset; ++Byte)
          if (const auto Part = SlotBytes.find(At + Byte);
              Part != SlotBytes.end() && !Part->second.ArgumentInset &&
              (Part->second.Stored || Part->second.Span ||
               Part->second.FirstLoad != UINT32_MAX)) {
            Bytes = Word;
            break;
          }
        if (Bytes < Word)
          At += Inset;
      }
      // As wide as the text reads it, where that is wider than is stated.
      if (Stated)
        if (const auto Use = SlotBytes.find(At); Use != SlotBytes.end())
          Bytes = std::max<unsigned>(
              Bytes, std::min<unsigned>(Use->second.Widest, Word));
      // An argument has the width named here, even when the body
      // only reads a byte of it. A byte at the high address of a
      // big-endian word is its low byte, not another stack argument.
      if (!Registers.LittleEndian && Bytes > 1)
        for (unsigned Byte = 0; Byte < Bytes; ++Byte) {
          auto Part = SlotBytes.find(At + Byte);
          if (Part == SlotBytes.end())
            continue;
          auto &Use = Part->second;
          if (!Byte) {
            if (Use.Bytes != Bytes)
              Use.Bytes = 0;
          } else if (Use.Widest <= Bytes - Byte && !Use.Span) {
            Use.Container = At;
            Use.Inside = true;
          }
        }
      type(Bytes);
      Text.push_back(' ');
      slot(At);
    }
    if (Variadic && Known->Arguments.Stack != 0)
      Text.append(", ...");
  }
  Text.append(")\n{\n");
  size_t BodyStart = Text.size();
  // Only a cell the heading declares has the width it was found to have.
  for (uint32_t Cell : Registers.IntegerArguments)
    if (Cell < ParameterBytes.size() && !CellTaken[Cell])
      ParameterBytes[Cell] = 0;
  if (!F.SharedFailure.empty()) {
    Text.append("    // Could not follow all shared code.\n    // ");
    Text.append(F.SharedFailure);
    Text.push_back('\n');
  }
  if (F.OverlappingStreams)
    Text.append("    // Overlapping instruction streams. Each path follows "
                "its own instruction boundaries.\n");
  if (F.OverlappingEntry)
    Text.append("    // Another listed entry starts inside a store immediate. "
                "Both instruction streams are shown separately.\n");
  if (!F.FloatingFailure.empty()) {
    Text.append("    // Partial listing. Floating stack not modeled because ");
    Text.append(F.FloatingFailure);
    Text.append(".\n");
  } else if (Body->UnverifiedReturn || Body->ConditionalStack ||
             !F.Gaps.empty())
    Text.append("    // Partial listing. Some instructions or successors are "
                "unknown.\n");
  if (F.ShowEntryRegisters)
    Text.append("    // Partial listing. Prototype unknown. Saved words are "
                "read from entry registers.\n");
  else if (Unprototyped)
    Text.append(
        "    // Prototype unknown. Incoming registers are shown directly.\n");
  if (Flow->returnsNothing() && Stated &&
      Stated->Returns == StatedFunction::Result::Integer &&
      Image.AArch64LinuxKernel && Image.Arch == Arch::AArch64)
    Text.append("    // Declared result is unused. At least one exit leaves "
                "no return value.\n");
  if (Protected)
    Text.append("    // Its stack protector is left out: the guard kept in "
                "the frame and the\n    // check of it before returning.\n");
  for (const auto &[Cell, Bytes, InputBytes, SignedHome] : SplitInputs) {
    Text.append("    ");
    type(Bytes, SignedHome);
    Text.push_back(' ');
    cellName(Cell);
    Text.append(" = (");
    type(Bytes, SignedHome);
    Text.push_back(')');
    if (InputBytes < Bytes) {
      Text.push_back('(');
      type(InputBytes);
      Text.push_back(')');
    }
    InputName(Cell);
    Text.append(";\n");
  }
  EndingReturnBegin = EndingReturnEnd = 0;
  if (!writeRegions())
    walk();
  // Where another way out returns a value, the `return;` says that this
  // one returns none, and stays.
  if (EndingReturnEnd == Text.size() && EndingReturnBegin != EndingReturnEnd &&
      (Flow->returnsNothing() || llvm::StringRef(Text).substr(BodyStart).find(
                                     "return ") == llvm::StringRef::npos))
    Text.resize(EndingReturnBegin);
  Text.append("}\n\n");
  // The heading says what the function returns: the widest of what its
  // `return` statements give back, or `void` where none gives a value.
  {
    std::string &Type = InsertionScratch;
    Type.clear();
    // Where the image marks every function an indirect branch may reach,
    // one that starts without the mark is reached by none.
    if (Registers.MarksBranchTargets)
      if (const uint8_t *Bytes = Image.readVA(F.Entry, 4);
          Bytes && x86BranchTargetMarkerLength(Bytes, 4) == 0)
        Type.append("__attribute__((nocf_check)) ");
    if (ClampedSum)
      typeName(Type, 8, true);
    else
      returnTypeName(Type);
    if (!Type.ends_with('*'))
      Type.push_back(' ');
    if (LineMarks)
      for (auto &[Byte, Address] : *LineMarks)
        if (Byte >= NameStart)
          Byte += Type.size();
    Text.insert(NameStart, Type);
    BodyStart += Type.size();
  }
  // The frame slots the text names, each declared with the width it is
  // read and written at, lowest first, before the statements.
  Declared.clear();
  for (const auto &[Offset, Use] : SlotBytes)
    if (Use.Named && Offset < 0 && !Use.Inside && !Use.Home &&
        (!Use.Array || Use.Container == Offset))
      Declared.push_back({Offset, Use.Widest, 0});
  declareObjects(Text, BodyStart);
  // And the registers it names that hold floating values, but those it
  // takes as parameters.
  FloatDeclared.clear();
  forEachSet(CellFloat, [&](uint32_t Cell) {
    if (CellNamed[Cell] && !Parameters[Cell])
      FloatDeclared.push_back(Cell);
  });
  // A quadword save may observe the incoming link and stack words even
  // in a function with only scalar parameters. Keep that state explicit
  // when the complete frame could not be proven private.
  llvm::SmallVector<uint32_t, 8> SPUInputs;
  if (Image.Arch == Arch::SPU)
    forEachSet(CellNamed, [&](uint32_t Cell) {
      if (Cell < spu::kRegisterCount * spu::kWordsPerRegister &&
          !CellTaken[Cell] && Flow->liveIn(G.Entry, Cell))
        SPUInputs.push_back(Cell);
    });
  // And the registers it assigns, which are its variables: all but those
  // its heading takes and the floating ones.
  RegistersDeclared.clear();
  forEachSet(CellAssigned, [&](uint32_t Cell) {
    if (!CellTaken[Cell] && !(Cell < CellFloat.size() && CellFloat[Cell]) &&
        !llvm::is_contained(SPUInputs, Cell))
      RegistersDeclared.push_back(Cell);
  });
  if (Declared.empty() && FloatDeclared.empty() && RegistersDeclared.empty() &&
      TakenInPart.empty() && SPUInputs.empty())
    return;
  llvm::sort(Declared, [](const DeclaredSlot &L, const DeclaredSlot &R) {
    return L.Offset < R.Offset;
  });
  // Compose only the declarations. Inserting them moves the body once
  // without first copying it to a second string.
  std::string &Declarations = InsertionScratch;
  Declarations.clear();
  Out = &Declarations;
  for (uint32_t Cell : SPUInputs) {
    Declarations.append("    ");
    typeName(Declarations, Registers.cellBytes(Cell), /*Signed=*/false);
    Declarations.push_back(' ');
    Declarations.append(registerName(Cell));
    if (Incoming.packedWord(Cell)) {
      const unsigned Lane = Cell % spu::kWordsPerRegister;
      const unsigned Shift =
          (spu::kWordsPerRegister - 1 - Lane) * spu::kWordBytes * kBitsPerByte;
      Declarations.append(" = (uint32_t)");
      if (Shift)
        Declarations.push_back('(');
      Declarations.append(registerName(Cell - Lane));
      Declarations.append("_in");
      if (Shift) {
        Declarations.append(" >> ");
        decimal(Shift);
        Declarations.push_back(')');
      }
      Declarations.append(";\n");
      continue;
    }
    Declarations.append(" = __spu_entry_word(");
    decimal(Cell / spu::kWordsPerRegister);
    Declarations.append(", ");
    decimal(Cell % spu::kWordsPerRegister);
    Declarations.append(");\n");
  }
  // The registers of one width share a line, in the order of the first of
  // each width.
  for (size_t I = 0; I < RegistersDeclared.size(); ++I) {
    const unsigned Bytes = Registers.cellBytes(RegistersDeclared[I]);
    const auto SameWidth = [&](uint32_t Cell) {
      return Registers.cellBytes(Cell) == Bytes;
    };
    if (llvm::any_of(llvm::ArrayRef(RegistersDeclared).take_front(I),
                     SameWidth))
      continue;
    Declarations.append("    ");
    typeName(Declarations, Bytes, /*Signed=*/false);
    bool First = true;
    for (uint32_t Cell : llvm::ArrayRef(RegistersDeclared).drop_front(I)) {
      if (!SameWidth(Cell))
        continue;
      Declarations.append(First ? " " : ", ");
      First = false;
      Declarations.append(registerName(Cell));
    }
    Declarations.append(";\n");
  }
  for (uint32_t Cell : TakenInPart) {
    Declarations.append("    ");
    typeName(Declarations, Registers.cellBytes(Cell), /*Signed=*/false);
    Declarations.push_back(' ');
    Declarations.append(registerName(Cell));
    Declarations.append(" = ");
    Declarations.append(firstPartName(Cell));
    Declarations.append(";\n");
  }
  for (uint32_t Cell : FloatDeclared) {
    Declarations.append("    ");
    Declarations.append(floatTypeName(CellFloat[Cell]));
    Declarations.push_back(' ');
    Declarations.append(registerName(Cell));
    Declarations.append(";\n");
  }
  for (const auto &[Offset, Bytes, Room] : Declared) {
    Declarations.append("    ");
    if (Room) {
      const bool Integer = integerObject(Offset, Room);
      type(Integer ? Room : 1);
      Declarations.push_back(' ');
      slot(Offset);
      if (!Integer) {
        Declarations.push_back('[');
        decimal(Room);
        Declarations.push_back(']');
      }
      Declarations.append(";\n");
      continue;
    }
    // An array of slots that overlap: its bytes.
    if (const uint32_t Span = SlotBytes.find(Offset)->second.Span) {
      Declarations.append("uint8_t ");
      slot(Offset);
      Declarations.push_back('[');
      decimal(Span);
      Declarations.append("];\n");
      continue;
    }
    const SlotUse &Use = SlotBytes.find(Offset)->second;
    if (Bytes == 10 && Use.Bytes == 10)
      Declarations.append(floatTypeName(10));
    else if (Use.Points != Pointee::None)
      Declarations.append(pointerType(Use.Points));
    else
      type(Bytes, Bytes == Use.Bytes && signedSlot(Offset, Use));
    if (Use.Points == Pointee::None)
      Declarations.push_back(' ');
    slot(Offset);
    Declarations.append(";\n");
  }
  // The statements' lines moved down by the declarations.
  if (LineMarks)
    for (auto &[Byte, Address] : *LineMarks)
      if (Byte >= BodyStart)
        Byte += Declarations.size();
  Out = &Text;
  Text.insert(BodyStart, Declarations);
}
