//===- HighCDeclaredObjects.cpp - Data objects of their declared types ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Debug information declares a program's data objects: where each begins
/// and its type, which sizes it.  The unit defines an object it reaches as
/// the program does, initialized with the bytes the image holds, and an
/// access in it prints as the member or the element it reaches.  An object C
/// cannot define so, or whose accesses need another alignment, stays the
/// bytes they reach.
//===----------------------------------------------------------------------===//

#include "../CDisplayFieldPath.h"
#include "HighCWriter.h"

#include "neverd/backend/Limits.h"
#include "neverd/ir/Limits.h"
#include "neverd/ir/SourceABI.h"
#include "neverd/loader/AArch64LinuxKernel.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <limits>

namespace neverd {
namespace {

/// Whether \p Type is a record whose members C initializes by name.
bool isRecord(const TypeRef &Type) {
  return Type && Type->Kind == NdTypeKind::Struct && !Type->IsEnum;
}

/// \p Type with a character of several bytes as the integer a record's
/// members of that type are declared with: another compiler's wchar_t need
/// not be as wide, and C declares char16_t and char32_t in a header not
/// every platform has.
TypeRef storageType(const TypeRef &Type) {
  if (Type->Kind == NdTypeKind::Int &&
      (Type->SourceName == "wchar_t" || Type->SourceName == "char16_t" ||
       Type->SourceName == "char32_t")) {
    TypeRef Unit = NdType::makeInt(Type->Size, false);
    // The name keeps the elements of an array text.
    Unit->SourceName = typeToC(Unit);
    return Unit;
  }
  if (Type->Kind != NdTypeKind::Array || !Type->ElemType)
    return Type;
  const TypeRef Element = storageType(Type->ElemType);
  return Element == Type->ElemType
             ? Type
             : NdType::makeArray(Element, Type->ArrayCount, Type->Size);
}

/// The alignment C gives an object of \p Type at least, or 0 where it is not
/// known.
uint64_t naturalAlignment(const TypeRef &Type, uint64_t PointerBytes) {
  const NdType *Element = Type.get();
  while (Element && Element->Kind == NdTypeKind::Array)
    Element = Element->ElemType.get();
  if (!Element)
    return 0;
  if (Element->Kind == NdTypeKind::Struct && !Element->IsEnum)
    return std::max(Element->FieldDisplayAlignment, Element->Alignment);
  // A 32-bit target may align a scalar of two words as one.
  return std::min<uint64_t>(Element->Size, PointerBytes);
}

/// The offsets in [\p Begin, \p End) of the slots the image relocates or a
/// data symbol binds, in order.
std::vector<uint64_t>
relocatedSlots(const BinaryImage &Image,
               const std::map<va_t, DataSymbolBinding> &Bindings, va_t Begin,
               va_t End) {
  std::vector<uint64_t> Slots;
  for (const std::set<va_t> *Relocated :
       {&Image.CodePtrRelocSlots, &Image.DataPtrRelocSlots})
    for (auto It = Relocated->lower_bound(Begin);
         It != Relocated->end() && *It < End; ++It)
      Slots.push_back(*It - Begin);
  for (auto It = Bindings.lower_bound(Begin);
       It != Bindings.end() && It->first < End; ++It)
    Slots.push_back(It->first - Begin);
  llvm::sort(Slots);
  Slots.erase(std::unique(Slots.begin(), Slots.end()), Slots.end());
  return Slots;
}

/// A part of an initializer as C writes it: a value, or a list of the parts
/// that are not zero.
struct Initializer {
  /// What names the part in the list that holds it: `.Member = `, `[3] = `.
  std::string Label;
  std::string Text;
  std::vector<Initializer> Parts;
  bool List = false;
};

/// The initializer of an object from the bytes the image holds of it.
class InitializerBuilder {
public:
  /// \p Named says what a relocated slot points to; without it the slot
  /// holds the image's number.  Of an object the unit defines only in part
  /// (ImageObject::PartsOnly) the parts it does not reach are zero.
  InitializerBuilder(HighCWriter &Writer, va_t Begin,
                     const HighCWriter::ImageObject &Object, bool Named)
      : Writer(Writer), Begin(Begin), Named(Named),
        Little(archLittleEndian(Writer.Opts.TheArch)),
        PointerBytes(Writer.Opts.Image->getPointerSize()),
        Bytes(Object.Type->Size) {
    const auto All =
        relocatedSlots(*Writer.Opts.Image, *Writer.DataSymbolBindings, Begin,
                       Begin + Bytes.size());
    if (!Object.PartsOnly) {
      read(0, Bytes.size());
      Slots = All;
      return;
    }
    for (const auto &[At, Reach] : Object.Reached)
      readScalars(Object.Type, 0, At - Begin, At - Begin + Reach, 0);
    // A slot the loader fills can hold zeros in the image.
    for (const uint64_t Slot : All)
      if (llvm::any_of(Read, [&](const auto &Part) {
            return Slot < Part.second && Part.first < Slot + PointerBytes;
          }))
        Slots.push_back(Slot);
  }

  /// Whether every byte of the \p Size at \p Offset is zero.
  bool zero(uint64_t Offset, uint64_t Size) const {
    if (slotIn(Offset, Size))
      return false;
    const auto First = Bytes.begin() + Offset;
    return std::all_of(First, First + Size,
                       [](uint8_t Byte) { return Byte == 0; });
  }

  /// The initializer of the part of \p Type at \p Offset, which is not zero;
  /// none where C cannot spell every byte of it.
  std::optional<Initializer> part(const TypeRef &Type, uint64_t Offset,
                                  unsigned Depth = 0) {
    if (!Type || !Type->Size || Depth > limits::ir::kNdTypesLayoutDepthLimit ||
        Offset > Bytes.size() || Type->Size > Bytes.size() - Offset)
      return std::nullopt;
    if (Type->Kind == NdTypeKind::Array)
      return array(Type, Offset, Depth);
    if (isRecord(Type))
      return record(Type, Offset, Depth);
    if (auto Text = scalar(Type, Offset)) {
      Initializer Value;
      Value.Text = std::move(*Text);
      return Value;
    }
    return std::nullopt;
  }

private:
  HighCWriter &Writer;
  const va_t Begin;
  const bool Named;
  const bool Little;
  const uint64_t PointerBytes;
  std::vector<uint8_t> Bytes;
  /// The parts [first, second) of the object read.
  std::vector<std::pair<uint64_t, uint64_t>> Read;
  std::vector<uint64_t> Slots;

  /// What a record's members say of C's initializers for it.
  struct Shape {
    /// The bits of each union without a name in it, or of the whole record,
    /// of which C initializes one member.
    std::vector<std::pair<uint32_t, uint32_t>> Unions;
    /// The names several members have, which name none of them.
    std::set<llvm::StringRef> Repeated;
  };
  std::map<const NdType *, Shape> Shapes;

  /// Reads the bytes [\p From, \p To) of the object.  One the image does not
  /// hold is zero, as static storage starts.
  void read(uint64_t From, uint64_t To) {
    Read.emplace_back(From, To);
    const va_t End = Writer.imageBytesEnd(Begin + From, Begin + To);
    for (va_t At = Begin + From; At < End; ++At)
      if (const uint8_t *Byte = Writer.Opts.Image->readVA(At, 1))
        Bytes[At - Begin] = *Byte;
  }

  /// Reads each scalar of the part of \p Type at \p Offset that a byte of
  /// [\p From, \p To) lies in, whole.
  void readScalars(const TypeRef &Type, uint64_t Offset, uint64_t From,
                   uint64_t To, unsigned Depth) {
    if (!Type || !Type->Size || To <= Offset || From >= Offset + Type->Size ||
        Offset + Type->Size > Bytes.size() ||
        Depth > limits::ir::kNdTypesLayoutDepthLimit)
      return;
    if (Type->Kind == NdTypeKind::Array && Type->ElemType &&
        Type->ElemType->Size) {
      const uint64_t Element = Type->ElemType->Size;
      for (uint64_t I = From > Offset ? (From - Offset) / Element : 0;
           (I + 1) * Element <= Type->Size && Offset + I * Element < To; ++I)
        readScalars(Type->ElemType, Offset + I * Element, From, To, Depth + 1);
      return;
    }
    if (!isRecord(Type)) {
      read(Offset, Offset + Type->Size);
      return;
    }
    // Bytes no member names stay the reached ones.
    read(std::max(From, Offset), std::min(To, Offset + Type->Size));
    Writer.Dbg->completeType(Type);
    for (size_t I = 0; I < Type->FieldDisplayTypes.size() &&
                       I < Type->FieldDisplayOffsets.size();
         ++I)
      readScalars(Type->FieldDisplayTypes[I],
                  Offset + Type->FieldDisplayOffsets[I], From, To, Depth + 1);
    for (const NdDisplayBitField &Bits : Type->FieldDisplayBits) {
      const uint64_t First = Offset + Bits.BitOffset / 8;
      const uint64_t Last =
          Offset + (uint64_t{Bits.BitOffset} + Bits.BitWidth + 7) / 8;
      if (First < To && Last > From && Last <= Bytes.size())
        read(First, Last);
    }
  }

  /// The first slot a byte of the \p Size at \p Offset lies in.
  std::optional<uint64_t> slotIn(uint64_t Offset, uint64_t Size) const {
    const auto Slot = std::lower_bound(
        Slots.begin(), Slots.end(),
        Offset >= PointerBytes ? Offset - PointerBytes + 1 : 0);
    if (Slot == Slots.end() || *Slot >= Offset + Size)
      return std::nullopt;
    return *Slot;
  }

  uint64_t number(uint64_t Offset, uint64_t Size) const {
    uint64_t Value = 0;
    for (uint64_t I = 0; I < Size; ++I)
      Value |= uint64_t{Bytes[Offset + I]} << (8 * (Little ? I : Size - I - 1));
    return Value;
  }

  /// The type an address is converted to for a pointer of \p Type.  The
  /// unit's definition of the record may qualify what that type names, a
  /// function's parameters say, which no type here states: C converts a
  /// pointer to void to every other.
  static std::string castType(const TypeRef &Type) {
    return Type->Pointee && (Type->Pointee->Kind == NdTypeKind::Func ||
                             Type->Pointee->Kind == NdTypeKind::Ptr)
               ? "void *"
               : typeToC(Type);
  }

  /// What the slot at \p Offset points to, as a value of \p Type.
  std::optional<std::string> target(const TypeRef &Type, uint64_t Offset) {
    const auto Address = Writer.relocatedSlotTarget(Begin + Offset);
    if (!Address)
      return std::nullopt;
    if (Type->Kind != NdTypeKind::Ptr)
      return Address;
    const TypeRef Pointee = Type->Pointee ? Type->Pointee : NdType::makeVoid();
    // A part of a declared object of the pointee's type needs no cast.
    if (Writer.Opts.Image->DataPtrRelocSlots.count(Begin + Offset))
      if (const auto Part =
              Writer.declaredPartAddress(number(Offset, PointerBytes), Pointee);
          Part && (Pointee->Kind == NdTypeKind::Void ||
                   typeToC(Part->Type) == typeToC(Type)))
        return Part->Text;
    const std::string Spelled = castType(Type);
    llvm::StringRef Operand(*Address);
    if (!Operand.consume_front("(uintptr_t)"))
      return "(" + Spelled + ")" + *Address;
    if (Operand.starts_with("\"") && Type->Pointee &&
        typeToC(Type->Pointee) == "char")
      return Operand.str();
    // `&x + 1` adds a byte to the integer, not an object to the pointer.
    if (!Operand.ends_with("\"") && Operand.contains(' '))
      return "(" + Spelled + ")(" + *Address + ")";
    return "(" + Spelled + ")" + Operand.str();
  }

  std::optional<std::string> scalar(const TypeRef &Type, uint64_t Offset) {
    const uint64_t Size = Type->Size;
    if (Size > sizeof(uint64_t) || !llvm::isPowerOf2_64(Size))
      return std::nullopt;
    // A slot no whole pointer or integer of its width holds keeps no address
    // in C.
    if (const auto Slot = slotIn(Offset, Size)) {
      if (*Slot != Offset || Size != PointerBytes ||
          (Type->Kind != NdTypeKind::Ptr && Type->Kind != NdTypeKind::Int))
        return std::nullopt;
      if (Named) {
        if (auto Address = target(Type, Offset))
          return Address;
        // The number stays; the reader sees what it is the address of.
        if (auto Held = heldNumber(Type, Offset);
            Held && Writer.Opts.EmitComments)
          if (const std::string Note =
                  Writer.relocatedTargetNote(Begin + Offset);
              !Note.empty())
            return *Held + " /* " + Note + " */";
      }
    }
    return heldNumber(Type, Offset);
  }

  /// The scalar of \p Type at \p Offset as the number the image holds.
  std::optional<std::string> heldNumber(const TypeRef &Type, uint64_t Offset) {
    const uint64_t Size = Type->Size;
    const uint64_t Value = number(Offset, Size);
    switch (Type->Kind) {
    case NdTypeKind::Int:
      if (isSourceBooleanType(Type) && Value > 1)
        return std::nullopt;
      if (Size == 1 && !isSourceBooleanType(Type))
        return character(Type, Value);
      return Writer.constStr(Value, Type);
    case NdTypeKind::Float:
      return Writer.floatConstantText(Value, Type);
    case NdTypeKind::Ptr:
      if (Size != PointerBytes || !hasCSpelling(Type))
        return std::nullopt;
      return "(" + castType(Type) + ")0x" + llvm::utohexstr(Value) +
             (Size == sizeof(uint64_t) ? "ull" : "u");
    case NdTypeKind::Struct:
      if (auto Name = Writer.enumeratorDisplay(Type, Value))
        return Name;
      return Writer.constStr(
          Value, NdType::makeInt(static_cast<uint16_t>(Size), Type->IsSigned));
    default:
      return std::nullopt;
    }
  }

  /// A byte of the type \p Type: text as its character, where the type is a
  /// character's.
  std::string character(const TypeRef &Type, uint64_t Value) const {
    if (Type->SourceName == "char" && Value >= ' ' && Value < 0x7f) {
      const char Char = static_cast<char>(Value);
      if (Char == '\'' || Char == '\\')
        return {'\'', '\\', Char, '\''};
      return {'\'', Char, '\''};
    }
    return Writer.constStr(Value, Type);
  }

  /// The string that initializes the array \p Type at \p Offset, where its
  /// elements hold text and leave room for the terminator C adds.
  std::optional<std::string> text(const TypeRef &Type, uint64_t Offset) const {
    const TypeRef &Element = Type->ElemType;
    const uint64_t Unit = Element->Size;
    if (Element->Kind != NdTypeKind::Int || isSourceBooleanType(Element) ||
        (Unit != 1 && ((Unit != sizeof(uint16_t) && Unit != sizeof(uint32_t)) ||
                       Element->IsSigned)) ||
        slotIn(Offset, Type->Size))
      return std::nullopt;
    const uint64_t Count = Type->Size / Unit;
    uint64_t Used = Count;
    while (Used && !number(Offset + (Used - 1) * Unit, Unit))
      --Used;
    // A few numbers that happen to be letters are no text where nothing says
    // the elements are characters.
    if (Used == Count ||
        Used * Unit > limits::backend::kHighCEmitterImageStringMaxBytes ||
        (Element->SourceName.empty() &&
         Used < limits::backend::kHighCDeclaredObjectMinText))
      return std::nullopt;
    std::string Text;
    for (uint64_t I = 0; I < Used; ++I) {
      const uint64_t Char = number(Offset + I * Unit, Unit);
      if (Char >= 0x7f ||
          (Char < ' ' && Char != '\t' && Char != '\n' && Char != '\r'))
        return std::nullopt;
      Text += static_cast<char>(Char);
    }
    const char *Quote = Unit == 1 ? "\"" : Unit == 2 ? "u\"" : "U\"";
    return Quote + escapeCString(Text) + "\"";
  }

  std::optional<Initializer> array(const TypeRef &Type, uint64_t Offset,
                                   unsigned Depth) {
    const TypeRef &Element = Type->ElemType;
    if (!Element || !Element->Size ||
        uint64_t{Element->Size} * Type->ArrayCount != Type->Size)
      return std::nullopt;
    Initializer Result;
    if (auto Text = text(Type, Offset)) {
      Result.Text = std::move(*Text);
      return Result;
    }
    Result.List = true;
    const bool Scalars =
        Element->Kind != NdTypeKind::Array && !isRecord(Element);
    uint64_t Next = 0;
    for (uint64_t I = 0; I < Type->ArrayCount; ++I) {
      const uint64_t At = Offset + I * Element->Size;
      if (zero(At, Element->Size))
        continue;
      auto Part = part(Element, At, Depth + 1);
      if (!Part)
        return std::nullopt;
      if (I != Next) {
        // An index names the element after more zeros than it takes to
        // write.
        std::string Index = "[" + std::to_string(I) + "] = ";
        if (Scalars && (I - Next) * 3 <= Index.size()) {
          Initializer Zero;
          Zero.Text = "0";
          Result.Parts.insert(Result.Parts.end(), I - Next, Zero);
        } else {
          Part->Label = std::move(Index);
        }
      }
      Result.Parts.push_back(std::move(*Part));
      Next = I + 1;
    }
    return Result;
  }

  const Shape &shapeOf(const TypeRef &Type) {
    const auto [It, Added] = Shapes.try_emplace(Type.get());
    Shape &Result = It->second;
    if (!Added)
      return Result;
    std::set<llvm::StringRef> Names;
    std::vector<std::pair<uint32_t, uint32_t>> Members;
    const auto Note = [&](llvm::StringRef Name, uint32_t First, uint32_t Bits) {
      if (!Names.insert(Name).second)
        Result.Repeated.insert(Name);
      Members.emplace_back(First, First + Bits);
    };
    for (size_t I = 0; I < Type->FieldDisplayOffsets.size(); ++I)
      if (const TypeRef &Member = Type->FieldDisplayTypes[I])
        Note(Type->FieldDisplayNames[I],
             uint32_t{Type->FieldDisplayOffsets[I]} * 8,
             uint32_t{Member->Size} * 8);
    for (const NdDisplayBitField &Bits : Type->FieldDisplayBits)
      Note(Bits.Name, Bits.BitOffset, Bits.BitWidth);
    // A system header may nest the members otherwise than the program's
    // definition does, and a definition nothing here knows may too: where
    // members share bits one member then initializes the record.
    const std::pair<uint32_t, uint32_t> Whole{0, uint32_t{Type->Size} * 8};
    if (Type->IsUnion) {
      Result.Unions = {Whole};
      return Result;
    }
    if (!Writer.RecordDefinitions.HeaderRecords.count(
            cNamedTypeSpelling(Type->SourceName)))
      if (auto Stated = Writer.Dbg->unnamedUnions(Type)) {
        Result.Unions = std::move(*Stated);
        return Result;
      }
    llvm::sort(Members);
    for (size_t I = 1; I < Members.size(); ++I)
      if (Members[I].first < Members[I - 1].second) {
        Result.Unions = {Whole};
        break;
      }
    return Result;
  }

  std::optional<Initializer> record(const TypeRef &Type, uint64_t Offset,
                                    unsigned Depth) {
    Writer.Dbg->completeType(Type);
    const size_t Count = Type->FieldDisplayOffsets.size();
    if (Type->FieldDisplayNames.size() != Count ||
        Type->FieldDisplayTypes.size() != Count)
      return std::nullopt;
    const Shape &Members = shapeOf(Type);

    // The bits no member initializes yet.
    std::vector<uint8_t> Left(Bytes.begin() + Offset,
                              Bytes.begin() + Offset + Type->Size);
    for (auto Slot = llvm::lower_bound(Slots, Offset);
         Slot != Slots.end() && *Slot < Offset + Type->Size; ++Slot)
      for (uint64_t At = *Slot;
           At < std::min(*Slot + PointerBytes, Offset + Type->Size); ++At)
        Left[At - Offset] = 0xff;
    const auto Remains = [&](uint64_t From, uint64_t To) {
      for (uint64_t Bit = From; Bit < To;) {
        if (Bit % 8 == 0 && To - Bit >= 8) {
          if (Left[Bit / 8])
            return true;
          Bit += 8;
          continue;
        }
        if (Left[Bit / 8] >> (Bit % 8) & 1)
          return true;
        ++Bit;
      }
      return false;
    };
    const auto Take = [&](uint64_t From, uint64_t To) {
      for (uint64_t Bit = From; Bit < To;)
        if (Bit % 8 == 0 && To - Bit >= 8) {
          Left[Bit / 8] = 0;
          Bit += 8;
        } else {
          Left[Bit / 8] &= static_cast<uint8_t>(~(1u << (Bit % 8)));
          ++Bit;
        }
    };

    std::vector<std::pair<uint64_t, Initializer>> Parts;
    // Initializes the bits [From, To) by the member \p Name.  Of a union the
    // first member that holds all of it that is not zero does.
    const auto Initialize = [&](llvm::StringRef Name, uint64_t From,
                                uint64_t To, auto Value) {
      if (To > uint64_t{Type->Size} * 8 || !Remains(From, To))
        return;
      for (const auto &[First, Last] : Members.Unions)
        if (From < Last && To > First &&
            (Remains(First, std::min<uint64_t>(From, Last)) ||
             Remains(std::max<uint64_t>(To, First), Last)))
          return;
      const auto Spelled = canonicalizeDisplayPath(Name);
      if (!Spelled || Members.Repeated.count(Name))
        return;
      std::optional<Initializer> Part = Value();
      if (!Part)
        return;
      Part->Label = "." + *Spelled + " = ";
      Parts.emplace_back(From, std::move(*Part));
      Take(From, To);
    };
    for (size_t I = 0; I < Count; ++I) {
      const TypeRef &Member = Type->FieldDisplayTypes[I];
      if (!Member || !Member->Size)
        continue;
      const uint64_t At = Type->FieldDisplayOffsets[I];
      Initialize(Type->FieldDisplayNames[I], At * 8, (At + Member->Size) * 8,
                 [&] { return part(Member, Offset + At, Depth + 1); });
    }
    if (Little)
      for (const NdDisplayBitField &Bits : Type->FieldDisplayBits)
        Initialize(Bits.Name, Bits.BitOffset,
                   uint64_t{Bits.BitOffset} + Bits.BitWidth,
                   [&]() -> std::optional<Initializer> {
                     return bitField(Offset * 8 + Bits.BitOffset, Bits);
                   });
    if (Remains(0, uint64_t{Type->Size} * 8))
      return std::nullopt;
    llvm::stable_sort(
        Parts, [](const auto &A, const auto &B) { return A.first < B.first; });
    Initializer Result;
    Result.List = true;
    for (auto &[From, Part] : Parts)
      Result.Parts.push_back(std::move(Part));
    return Result;
  }

  std::optional<Initializer> bitField(uint64_t First,
                                      const NdDisplayBitField &Bits) const {
    // A slot in a bit-field keeps no address.
    if (!Bits.BitWidth || Bits.BitWidth > 64 ||
        slotIn(First / 8, (First + Bits.BitWidth + 7) / 8 - First / 8))
      return std::nullopt;
    uint64_t Value = 0;
    for (uint32_t I = 0; I < Bits.BitWidth; ++I) {
      const uint64_t Bit = First + I;
      Value |= uint64_t{Bytes[Bit / 8] >> (Bit % 8) & 1u} << I;
    }
    Initializer Result;
    Result.Text =
        Bits.IsSigned && Bits.BitWidth < 64 && Value >> (Bits.BitWidth - 1) & 1
            ? std::to_string(llvm::SignExtend64(Value, Bits.BitWidth))
            : Writer.constStr(Value);
    return Result;
  }
};

/// \p Part on one line.
std::string flatText(const Initializer &Part) {
  if (!Part.List)
    return Part.Text;
  std::string Text = "{";
  for (const Initializer &Inner : Part.Parts)
    Text += (Text.size() == 1 ? " " : ", ") + Inner.Label + flatText(Inner);
  return Text + " }";
}

/// \p Part after \p Column characters of a line whose text \p Indent spaces
/// precede: on that line where it fits, else a list of a few parts a line.
std::string laidOutText(const Initializer &Part, size_t Column, size_t Indent) {
  std::string Flat = flatText(Part);
  if (!Part.List ||
      Column + Flat.size() <= limits::backend::kHighCDeclaredObjectLineChars)
    return Flat;
  const std::string Margin(Indent + 2, ' ');
  std::string Text = "{\n", Line;
  const auto Finish = [&] {
    if (!Line.empty())
      Text += Margin + Line + "\n";
    Line.clear();
  };
  for (const Initializer &Inner : Part.Parts) {
    std::string Piece =
        Inner.Label +
        laidOutText(Inner, Indent + 2 + Inner.Label.size() + 1, Indent + 2) +
        ",";
    if (Inner.List || Indent + 2 + Line.size() + 1 + Piece.size() >
                          limits::backend::kHighCDeclaredObjectLineChars)
      Finish();
    Line += (Line.empty() ? "" : " ") + Piece;
    if (Inner.List)
      Finish();
  }
  Finish();
  return Text + std::string(Indent, ' ') + "}";
}

} // namespace

const std::pair<const va_t, HighCWriter::ImageObject> *
HighCWriter::declaredObjectAt(va_t Address) const {
  if (!HasDeclaredObjects)
    return nullptr;
  const auto After = ImageObjects.upper_bound(Address);
  if (After == ImageObjects.begin())
    return nullptr;
  const auto &Object = *std::prev(After);
  return Object.second.Declared &&
                 Address - Object.first < Object.second.Type->Size
             ? &Object
             : nullptr;
}

std::optional<HighCWriter::DeclaredObjectSum>
HighCWriter::declaredObjectSum(const HighExpr &Addr) const {
  if (!HasDeclaredObjects)
    return std::nullopt;
  const unsigned Width = pointerBytes(Opts.TheArch);
  DeclaredObjectSum Sum;
  const std::pair<const va_t, ImageObject> *Object = nullptr;
  bool Exact = true;
  // Everything is computed as wide as an address, so a product of a sum is
  // the sum of its products.
  const std::function<void(const HighExpr &, uint64_t, unsigned)> Collect =
      [&](const HighExpr &E, uint64_t Scale, unsigned Depth) {
        const HighExpr *Term = &E;
        const auto Wide = [&](const HighExpr &Value) {
          return Value.Type && Value.Type->Size == Width &&
                 (Value.Type->Kind == NdTypeKind::Int ||
                  Value.Type->Kind == NdTypeKind::Ptr);
        };
        while (
            (Term->Kind == ExprKind::Cast || Term->Kind == ExprKind::BitCast) &&
            Term->Operands.size() == 1 && Term->Operands[0] && Wide(*Term) &&
            Wide(*Term->Operands[0]))
          Term = Term->Operands[0].get();
        if (!Wide(*Term) || Depth > limits::kMaxIntegerViewUnwrapDepth) {
          Exact = false;
          return;
        }
        if (Term->Kind == ExprKind::Const) {
          Sum.Constant += Term->ConstVal * Scale;
          if (Scale != 1 || isPlainNumber(*Term))
            return;
          if (const auto *Held = declaredObjectAt(Term->ConstVal)) {
            // Two addresses add up to none.
            Exact &= !Object;
            Object = Held;
          }
          return;
        }
        if (Term->Kind == ExprKind::Var || Term->Kind == ExprKind::Phi) {
          // A local that prints as its value, which holds the address.
          const auto Forward = ValueForward.find(varName(Term->Var));
          if (Scale == 1 && Forward != ValueForward.end() && Forward->second &&
              Forward->second != Term &&
              Forward->second->Kind == ExprKind::BinOp &&
              indexedImageBase(*Forward->second))
            return Collect(*Forward->second, Scale, Depth + 1);
        }
        if (Term->Kind == ExprKind::BinOp && Term->Operands.size() == 2 &&
            Term->Operands[0] && Term->Operands[1]) {
          const HighExpr &Left = *Term->Operands[0];
          const HighExpr &Right = *Term->Operands[1];
          const auto Number = [](const HighExpr &Value) {
            return Value.Kind == ExprKind::Const &&
                   !isExactAddressProvenance(Value.ConstProvenance);
          };
          switch (Term->Op) {
          case NdOp::INT_ADD:
            Collect(Left, Scale, Depth + 1);
            Collect(Right, Scale, Depth + 1);
            return;
          case NdOp::INT_SUB:
            if (!Number(Right))
              break;
            Sum.Constant -= Right.ConstVal * Scale;
            Collect(Left, Scale, Depth + 1);
            return;
          case NdOp::INT_MULT:
            if (Number(Right))
              return Collect(Left, Scale * Right.ConstVal, Depth + 1);
            if (Number(Left))
              return Collect(Right, Scale * Left.ConstVal, Depth + 1);
            break;
          case NdOp::INT_LEFT:
            if (Number(Right) && Right.ConstVal < Width * 8)
              return Collect(Left, Scale << Right.ConstVal, Depth + 1);
            break;
          default:
            break;
          }
        }
        for (auto &[Index, Stride] : Sum.Indexes)
          if (Index->structuralEq(*Term)) {
            Stride += Scale;
            return;
          }
        Sum.Indexes.emplace_back(Term, Scale);
      };
  Collect(Addr, 1, 0);
  if (Width == sizeof(uint32_t)) {
    Sum.Constant = static_cast<uint32_t>(Sum.Constant);
    for (auto &[Index, Stride] : Sum.Indexes)
      Stride = static_cast<uint32_t>(Stride);
  }
  if (!Exact || !Object || Sum.Indexes.empty() ||
      declaredObjectAt(Sum.Constant) != Object)
    return std::nullopt;
  llvm::sort(Sum.Indexes,
             [](const auto &A, const auto &B) { return A.second > B.second; });
  return Sum;
}

std::string HighCWriter::subscriptText(const HighExpr &Index, uint64_t First) {
  const TypeRef Word = NdType::makeInt(pointerBytes(Opts.TheArch), false);
  constexpr int AddPrec = 9;
  if (First)
    return integerView(Index, Word, AddPrec) + " + " + std::to_string(First);
  // C extends a narrower subscript as its type says.
  if (Index.Kind == ExprKind::UnaryOp &&
      (Index.Op == NdOp::INT_ZEXT || Index.Op == NdOp::INT_SEXT) &&
      Index.Operands.size() == 1 && Index.Operands[0] &&
      Index.Operands[0]->Type) {
    const HighExpr &Narrow = *Index.Operands[0];
    std::string Text = exprStr(Narrow);
    if (const auto Printed = printedIntegerType(Narrow);
        Printed && Printed->first == Narrow.Type->Size &&
        Printed->second == (Index.Op == NdOp::INT_SEXT))
      return Text;
  }
  return integerView(Index, Word, 0);
}

std::optional<HighCWriter::DeclaredElement>
HighCWriter::declaredElement(const HighExpr &Addr, uint16_t AccessSize,
                             NdAccessClass Class) const {
  const auto Sum = declaredObjectSum(Addr);
  if (!Sum)
    return std::nullopt;
  const auto &[Begin, Object] = *declaredObjectAt(Sum->Constant);
  // Walks into Type at Offset with the terms from Next on.  Around is the
  // size of the element that holds all this lies in, one of several a
  // constant chose: an index over all of it may go on into the next.
  const std::function<bool(DeclaredElement &, const TypeRef &, uint64_t, size_t,
                           uint64_t, bool, unsigned)>
      Walk = [&](DeclaredElement &Out, const TypeRef &Type, uint64_t Offset,
                 size_t Next, uint64_t Around, bool OfClass, unsigned Depth) {
        if (!Type || !Type->Size ||
            Depth > limits::ir::kNdTypesLayoutDepthLimit)
          return false;
        const bool Varies = Next < Sum->Indexes.size();
        if (!Varies && !Offset && !AccessSize &&
            Type->Kind != NdTypeKind::Array) {
          Out.Type = Type;
          return true;
        }
        if (Type->Kind == NdTypeKind::Array) {
          const uint64_t Stride = Type->ElemType ? Type->ElemType->Size : 0;
          if (!Stride || Offset / Stride >= Type->ArrayCount)
            return false;
          const uint64_t First = Offset / Stride;
          Offset %= Stride;
          if (!Varies || Sum->Indexes[Next].second != Stride) {
            Out.After += "[" + std::to_string(First) + "]";
            return Walk(Out, Type->ElemType, Offset, Next,
                        Type->ArrayCount > 1 ? Stride : Around, OfClass,
                        Depth + 1);
          }
          // An array of one element at a record's end may stand for more.
          if (Type->ArrayCount == 1 || Type->Size == Around)
            return false;
          Out.Subscripts.push_back(
              {std::move(Out.After), Sum->Indexes[Next].first, First});
          Out.After.clear();
          return Walk(Out, Type->ElemType, Offset, Next + 1, /*Around=*/0,
                      OfClass, Depth + 1);
        }
        if (!isRecord(Type)) {
          Out.Type = Type;
          return !Varies && !Offset && Type->Size == AccessSize &&
                 (!OfClass || Type->accessClass() == Class);
        }
        Dbg->completeType(Type);
        if (!Varies) {
          auto Reached =
              declaredPartIn({"", Type, Offset}, AccessSize,
                             /*EnterNestedAtZero=*/AccessSize != 0, Class);
          if (!Reached || (OfClass && Reached->Type->accessClass() != Class))
            return false;
          Out.After += Reached->Text;
          Out.Type = std::move(Reached->Type);
          return true;
        }
        const size_t Count = Type->FieldDisplayOffsets.size();
        if (Type->FieldDisplayNames.size() != Count ||
            Type->FieldDisplayTypes.size() != Count)
          return false;
        for (size_t I = 0; I < Count; ++I) {
          const TypeRef &Member = Type->FieldDisplayTypes[I];
          const uint64_t At = Type->FieldDisplayOffsets[I];
          if (!Member || Offset < At || Offset - At >= Member->Size)
            continue;
          const auto Name = canonicalizeDisplayPath(Type->FieldDisplayNames[I]);
          if (!Name)
            continue;
          DeclaredElement Inner = Out;
          Inner.After += "." + *Name;
          if (Walk(Inner, Member, Offset - At, Next, Around, OfClass,
                   Depth + 1)) {
            Out = std::move(Inner);
            return true;
          }
        }
        return false;
      };
  // Of the members that share bytes one of the access's class is reached,
  // else any of its size.
  for (const bool OfClass : {true, false}) {
    if (OfClass && Class == NdAccessClass::Unknown)
      continue;
    DeclaredElement Out;
    Out.After = Object.Name;
    if (Walk(Out, Object.Type, Sum->Constant - Begin, 0, 0, OfClass, 0))
      return Out;
  }
  return std::nullopt;
}

std::optional<HighCWriter::TypedIndexAccess>
HighCWriter::declaredIndexAccess(const HighExpr &Addr, uint16_t AccessSize,
                                 NdAccessClass Class) {
  auto Element = declaredElement(Addr, AccessSize, Class);
  if (!Element)
    return std::nullopt;
  TypedIndexAccess Out;
  for (const DeclaredElement::Subscript &Subscript : Element->Subscripts) {
    if (!Out.Index.empty())
      Out.Base += "[" + Out.Index + "]";
    Out.Base += Subscript.Before;
    Out.Index = subscriptText(*Subscript.Index, Subscript.First);
  }
  Out.Member = std::move(Element->After);
  Out.ElemType = std::move(Element->Type);
  return Out;
}

std::optional<HighCWriter::DeclaredPart>
HighCWriter::declaredElementAddress(const HighExpr &Addr,
                                    const TypeRef &Pointee) {
  const auto Element =
      declaredIndexAccess(Addr, /*AccessSize=*/0, NdAccessClass::Unknown);
  if (!Element)
    return std::nullopt;
  return partAddress({Element->text(), Element->ElemType}, Pointee);
}

std::optional<HighCWriter::AssignedPlace>
HighCWriter::assignedPlace(const HighExpr &Addr, uint16_t AccessSize,
                           NdAccessClass Class) {
  if (auto Member = renderMemberAccess(Addr, AccessSize, Class, /*Store=*/true))
    return AssignedPlace{std::move(*Member),
                         typedMemberType(Addr, AccessSize, Class),
                         memberOfDefinedRecord(Addr)};
  if (auto Element = declaredIndexAccess(Addr, AccessSize, Class))
    return AssignedPlace{Element->text(), std::move(Element->ElemType),
                         /*Defined=*/true};
  return std::nullopt;
}

bool HighCWriter::notesImageObject(va_t Address) const {
  if (ImageObjects.count(Address))
    return true;
  const auto *Object = declaredObjectAt(Address);
  return Object && Object->second.Reached.count(Address);
}

TypeRef HighCWriter::definableObjectType(va_t Address, uint64_t Bytes) {
  const auto Object = Dbg->resolveDataObject(Address);
  if (!Object || Object->Addr != Address || !Object->Type ||
      Object->Type->Size != Bytes)
    return nullptr;
  const NdType *Element = Object->Type.get();
  TypeRef Held = Object->Type;
  for (unsigned Depth = 0; Element->Kind == NdTypeKind::Array; ++Depth) {
    if (Depth > limits::ir::kNdTypesLayoutDepthLimit || !Element->ElemType ||
        !Element->ElemType->Size ||
        uint64_t{Element->ElemType->Size} * Element->ArrayCount !=
            Element->Size)
      return nullptr;
    Held = Element->ElemType;
    Element = Held.get();
  }
  const unsigned PointerBytes = Opts.Image->getPointerSize();
  switch (Held->Kind) {
  case NdTypeKind::Int:
    if (Held->Size > sizeof(uint64_t) || !llvm::isPowerOf2_32(Held->Size))
      return nullptr;
    break;
  case NdTypeKind::Float:
    if (Held->Size != sizeof(float) && Held->Size != sizeof(double))
      return nullptr;
    break;
  case NdTypeKind::Ptr:
    // The writer declares a global pointer already with what it points to.
    if (Held == Object->Type || Held->Size != PointerBytes)
      return nullptr;
    break;
  case NdTypeKind::Struct:
    if (Held->SourceName.empty())
      return nullptr;
    if (Held->IsEnum) {
      if (Held->Size > sizeof(uint64_t) || !llvm::isPowerOf2_32(Held->Size) ||
          !llvm::is_contained(RecordDefinitions.Enumerations,
                              cNamedTypeSpelling(Held->SourceName)))
        return nullptr;
      break;
    }
    Dbg->completeType(Held);
    if (Held->Passing == NdRecordPassing::Complex ||
        (Held->FieldDisplaySize && Held->FieldDisplaySize != Held->Size))
      return nullptr;
    if (!holdsRecord(Held)) {
      wantRecord(Held);
      return nullptr;
    }
    break;
  default:
    return nullptr;
  }
  return hasCSpelling(Held) ? storageType(Object->Type) : nullptr;
}

bool HighCWriter::definesDeclaredObjects() const {
  // A view of a relocatable object, a kernel or an image whose storage it
  // reads in place keeps every distance between the image's objects.
  return Dbg && Opts.Image && Opts.RecordDefinitions && Opts.EmitIncludes &&
         !Opts.Image->IsRelocatable && !Opts.Image->AArch64LinuxKernel &&
         !Opts.Image->X86LinuxSites && !readsOriginalImageStorage();
}

bool HighCWriter::adoptDeclaredObjects(
    std::set<va_t> &Declined, const std::map<va_t, std::string> &Copied,
    const std::map<va_t, uint16_t> &Guards) {
  if (!definesDeclaredObjects())
    return false;
  bool Changed = false;
  // Where the objects walked so far end: one of them may enclose the next.
  va_t Covered = 0;
  const auto Cover = [&](va_t At, const ImageObject &Obj) {
    uint64_t Extent = std::max<uint64_t>(
        Obj.IndexedBytes,
        Obj.String ? Obj.ArrayBytes : (Obj.Type ? Obj.Type->Size : 0));
    // An address the code uses as a value reaches its object whole.
    if (Obj.AddressTaken)
      if (const auto Object = sizedObjectAt(At); Object && Object->first == At)
        Extent = std::max(Extent, Object->second);
    Covered = std::max(
        Covered, At + std::min(Extent, std::numeric_limits<va_t>::max() - At));
  };
  for (auto It = ImageObjects.begin(); It != ImageObjects.end();) {
    const auto Object = sizedObjectAt(It->first);
    if (!Object ||
        Object->second > std::numeric_limits<va_t>::max() - Object->first) {
      Cover(It->first, It->second);
      ++It;
      continue;
    }
    const va_t Begin = Object->first;
    const va_t End = Begin + Object->second;
    const auto Own = ImageObjects.find(Begin);
    if (Own != ImageObjects.end() && Own->second.Declared) {
      const auto Use = Covered > Begin ? std::nullopt
                                       : declaredObjectUse(Begin, End, Guards);
      if (Use) {
        Changed |= takeDeclaredObject(Begin, End, Own->second.Type, *Use);
      } else {
        // Something the unit reaches later fits no declared type.
        dropDeclaredObject(Own->second);
        Declined.insert(Begin);
        Changed = true;
      }
    } else if (!Declined.count(Begin)) {
      const auto Copy = Copied.lower_bound(Begin);
      const auto Use =
          Covered > Begin || (Copy != Copied.end() && Copy->first < End)
              ? std::nullopt
              : declaredObjectUse(Begin, End, Guards);
      const TypeRef Type =
          Use ? definableObjectType(Begin, Object->second) : nullptr;
      if (Type && canDefineDeclared(Begin, Type, *Use))
        Changed |= takeDeclaredObject(Begin, End, Type, *Use);
      else
        Declined.insert(Begin);
    }
    for (It = ImageObjects.lower_bound(Begin);
         It != ImageObjects.end() && It->first < End; ++It)
      Cover(It->first, It->second);
  }
  // The source map lists the objects, not the parts the walk noted.
  if (Changed && Opts.SourceMap)
    for (auto It = Opts.SourceMap->Variables.begin();
         It != Opts.SourceMap->Variables.end();) {
      const SourceVariable &Variable = It->second;
      const bool Part = llvm::StringRef(Variable.Id).starts_with("global:") &&
                        declaredObjectAt(Variable.Address);
      It = Part ? Opts.SourceMap->Variables.erase(It) : std::next(It);
    }
  return Changed;
}

std::optional<HighCWriter::DeclaredObjectUse>
HighCWriter::declaredObjectUse(va_t Begin, va_t End,
                               const std::map<va_t, uint16_t> &Guards) const {
  // A type the user gives a part says more than the declaration.
  if (Opts.VariableTypes) {
    const auto Stated = Opts.VariableTypes->Globals.lower_bound(Begin);
    if (Stated != Opts.VariableTypes->Globals.end() && Stated->first < End)
      return std::nullopt;
  }
  if (Opts.Image->hasMachOAuthenticatedPointerIn(Begin, End - Begin) ||
      linkedObjectAt(Begin))
    return std::nullopt;
  DeclaredObjectUse Use;
  const auto Reach = [&](va_t At, uint64_t Bytes) {
    uint64_t &Reached = Use.Reached[At];
    Reached = std::max(Reached, Bytes);
  };
  for (auto It = ImageObjects.lower_bound(Begin);
       It != ImageObjects.end() && It->first < End; ++It) {
    const auto &[At, Obj] = *It;
    // Another name inside the object is one its declaration does not give.
    if ((At != Begin && !Obj.Symbol.empty()) || !Obj.Header.empty() ||
        Obj.HeaderBytes || Obj.UsesOriginalAddress ||
        Obj.Name == "__security_cookie")
      return std::nullopt;
    Use.Written |= Obj.Written;
    Use.AddressTaken |= Obj.AddressTaken;
    Use.HoldsPointers |= Obj.HoldsPointers;
    // Code that moves an address over the object knows no more of it than
    // the alignment the object has in the image.
    Use.WalkedBytes = std::max(Use.WalkedBytes, Obj.WalkedBytes);
    Use.Alignment =
        std::max({Use.Alignment, uint64_t{Obj.AlignedBytes},
                  std::min<uint64_t>(llvm::PowerOf2Ceil(Obj.WalkedBytes),
                                     Begin & (~Begin + 1)),
                  Obj.AtomicBytes
                      ? std::min<uint64_t>(llvm::PowerOf2Ceil(Obj.AtomicBytes),
                                           kMaxAtomicAccessBytes)
                      : uint64_t{1}});
    if (Obj.Declared) {
      for (const auto &[Part, Bytes] : Obj.Reached)
        Reach(Part, Bytes);
      Use.Whole |= !Obj.PartsOnly;
    }
    // What an address reaches that the code uses as a value, or that stands
    // in for no access, only the object bounds.
    uint64_t Bytes = Obj.IndexedBytes;
    if (Obj.AddressTaken || (Obj.WeakType && !Bytes))
      Bytes = End - At;
    if (Bytes)
      Use.Whole = true;
    if (!Obj.WeakType && !Obj.Declared && Obj.Type)
      Bytes = std::max<uint64_t>(Bytes, Obj.Type->Size);
    for (const uint16_t Width : Obj.MemoryWidths)
      Bytes = std::max<uint64_t>(Bytes, Width);
    if (Bytes > End - At)
      return std::nullopt;
    if (Bytes)
      Reach(At, Bytes);
  }
  // An alignment guard can lie at an address no access starts at.
  for (auto It = Guards.lower_bound(Begin);
       It != Guards.end() && It->first < End; ++It)
    Use.Alignment = std::max<uint64_t>(Use.Alignment, It->second);
  // Aligned as the image is there, C keeps every address in the object as
  // aligned; no alignment gives it another residue.
  if (Begin % Use.Alignment)
    return std::nullopt;
  return Use;
}

bool HighCWriter::canDefineDeclared(va_t Begin, const TypeRef &Type,
                                    const DeclaredObjectUse &Use) {
  const std::string Name = imageSymbolName(Begin).Raw;
  if (Name.empty() || libc::headerOfDataObject(Name) ||
      (Use.Alignment > 1 &&
       !naturalAlignment(Type, Opts.Image->getPointerSize())))
    return false;
  // A string the code reaches by its address alone reads best as one, where
  // it fills the array.
  if (Use.Reached.size() == 1 && Use.Reached.begin()->first == Begin &&
      Type->Kind == NdTypeKind::Array &&
      Type->ElemType->Kind == NdTypeKind::Int && !Use.Written)
    if (const auto It = ImageObjects.find(Begin);
        It != ImageObjects.end() && It->second.MemoryWidths.empty())
      if (const auto String =
              imageCString(Opts.Image, Begin, SharedRelocations);
          String && String->Bytes == Type->Size)
        return false;
  ImageObject Object;
  Object.Type = Type;
  Object.Reached = Use.Reached;
  Object.PartsOnly = definesPartsOnly(Begin, Type, Use);
  return declaredInitializer(Begin, Object, /*Slots=*/false).has_value();
}

bool HighCWriter::definesPartsOnly(va_t Begin, const TypeRef &Type,
                                   const DeclaredObjectUse &Use) const {
  return !Opts.WholeProgram && !Use.Whole &&
         imageBytesEnd(Begin, Begin + Type->Size) - Begin >
             limits::backend::kHighCDeclaredObjectViewBytes;
}

bool HighCWriter::takeDeclaredObject(va_t Begin, va_t End, const TypeRef &Type,
                                     const DeclaredObjectUse &Use) {
  // The declaration names the object; the walk may have reached parts of it
  // alone.
  if (!ImageObjects.count(Begin))
    noteImageObject(Begin, nullptr, false);
  ImageObject &Obj = ImageObjects[Begin];
  const bool PartsOnly = definesPartsOnly(Begin, Type, Use);
  const bool Changed =
      !Obj.Declared || Obj.Reached != Use.Reached || Obj.PartsOnly != PartsOnly;
  Obj.Type = Type;
  Obj.DebugType.reset();
  Obj.Declared = HasDeclaredObjects = true;
  Obj.PartsOnly = PartsOnly;
  Obj.Reached = Use.Reached;
  Obj.Written = Use.Written;
  Obj.AddressTaken = Use.AddressTaken;
  Obj.HoldsPointers = Use.HoldsPointers;
  Obj.AlignedBytes = static_cast<uint16_t>(Use.Alignment);
  Obj.WalkedBytes = Use.WalkedBytes;
  Obj.AtomicBytes = 0;
  Obj.WeakType = Obj.CallSlot = false;
  Obj.MemoryWidths.clear();
  Obj.IndexedBytes = Obj.ArrayBytes = 0;
  Obj.String.reset();
  Obj.PointsTo.reset();
  ImageObjects.erase(ImageObjects.upper_bound(Begin),
                     ImageObjects.lower_bound(End));
  return Changed;
}

void HighCWriter::dropDeclaredObject(ImageObject &Obj) {
  Obj.IndexedBytes = Obj.Type->Size;
  Obj.Type = NdType::makeInt(1, false);
  Obj.WeakType = true;
  Obj.Declared = Obj.PartsOnly = false;
  Obj.Reached.clear();
}

std::optional<std::string>
HighCWriter::declaredInitializer(va_t Address, const ImageObject &Obj,
                                 bool Slots) {
  InitializerBuilder Builder(*this, Address, Obj, Slots);
  if (Builder.zero(0, Obj.Type->Size))
    return std::string();
  const auto Value = Builder.part(Obj.Type, 0);
  if (!Value)
    return std::nullopt;
  if (!Slots)
    return flatText(*Value);
  // The declaration is on the line the initializer begins on.
  return laidOutText(*Value, declarationToC(Obj.Type, Obj.Name).size() + 3, 0);
}

bool HighCWriter::declaredObjectHoldsNames(va_t Address,
                                           const ImageObject &Obj) const {
  return llvm::any_of(relocatedSlots(*Opts.Image, *DataSymbolBindings, Address,
                                     Address + Obj.Type->Size),
                      [&](uint64_t Slot) {
                        return relocatedSlotTarget(Address + Slot).has_value();
                      });
}

void HighCWriter::writeDeclaredObject(va_t Address, const ImageObject &Obj) {
  if (Opts.EmitComments)
    OS << "/* neverd.image: 0x" << llvm::utohexstr(Address) << " .. 0x"
       << llvm::utohexstr(Address + Obj.Type->Size)
       << (Obj.Readable.empty() ? "" : " ") << Obj.Readable << " */\n";
  // C refuses an alignment weaker than the type's own.
  if (Obj.AlignedBytes > 1 &&
      Obj.AlignedBytes >
          naturalAlignment(Obj.Type, Opts.Image->getPointerSize()))
    OS << "_Alignas(" << Obj.AlignedBytes << ") ";
  OS << declarationToC(Obj.Type, Obj.Name);
  const auto Value = declaredInitializer(Address, Obj, /*Slots=*/true);
  if (!Value)
    throw std::runtime_error("HighC declared object has no C initializer");
  if (!Value->empty())
    OS << " = " << *Value;
  OS << ";";
  if (Obj.PartsOnly && Opts.EmitComments)
    OS << " /* only the parts this unit reads are initialized */";
  OS << "\n";
}

} // namespace neverd
