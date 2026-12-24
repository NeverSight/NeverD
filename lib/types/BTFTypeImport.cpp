//===- BTFTypeImport.cpp - Local types from Linux BTF ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/types/BTFTypeImport.h"

#include "neverd/support/BinaryEncoding.h"
#include "neverd/types/Limits.h"
#include "neverd/types/LocalTypes.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/DebugInfo/BTF/BTF.h"
#include "llvm/Support/Error.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd::types {
namespace {

using namespace llvm::BTF;
using Bytes = llvm::ArrayRef<uint8_t>;

struct Table {
  Bytes Types;
  llvm::StringRef Strings;
};

// The LLVM object reader requires an ObjectFile. A linked Image has lost
// the ELF framing. Use the same checked byte reader for both containers;
// never cast a potentially unaligned type stream to native structs.
std::optional<Table> tableAt(Bytes Data) {
  if (Data.size() < HeaderSize || readLE<uint16_t>(Data.data()) != MAGIC ||
      Data[2] != VERSION || Data[3])
    return std::nullopt;
  const auto Word = [&](size_t I) { return readLE<uint32_t>(Data.data() + I); };
  const uint32_t H = Word(4), T = Word(8), N = Word(12), S = Word(16),
                 L = Word(20);
  if (H < HeaderSize || H % 4 || T % 4 || N % 4 || !N || !L ||
      uint64_t(T) + N > S || uint64_t(H) + S + L > Data.size())
    return std::nullopt;
  Data = Data.drop_front(H);
  if (Data[S] || Data[size_t(S) + L - 1])
    return std::nullopt;
  return Table{
      Data.slice(T, N),
      llvm::StringRef(reinterpret_cast<const char *>(Data.data() + S), L)};
}

struct Entry {
  llvm::StringRef Name;
  const uint8_t *Payload;
  uint32_t Value; // size in bytes or a referenced type ID
  uint16_t Count;
  uint8_t Kind;
  bool Flag;

  uint32_t word(unsigned Offset) const {
    return readLE<uint32_t>(Payload + Offset);
  }

  bool record() const {
    return Kind == BTF_KIND_STRUCT || Kind == BTF_KIND_UNION;
  }
  bool enumeration() const {
    return Kind == BTF_KIND_ENUM || Kind == BTF_KIND_ENUM64;
  }
};

std::optional<unsigned> payloadBytes(unsigned Kind, unsigned Count) {
  switch (Kind) {
  case BTF_KIND_STRUCT:
  case BTF_KIND_UNION:
    return Count * BTFMemberSize;
  case BTF_KIND_ENUM:
    return Count * BTFEnumSize;
  case BTF_KIND_ENUM64:
    return Count * BTFEnum64Size;
  case BTF_KIND_FUNC_PROTO:
    return Count * BTFParamSize;
  case BTF_KIND_DATASEC:
    return Count * BTFDataSecVarSize;
  case BTF_KIND_FUNC:
    if (Count <= 2)
      return 0; // linkage
    return std::nullopt;
  }
  if (Count)
    return std::nullopt;
  switch (Kind) {
  case BTF_KIND_INT:
  case BTF_KIND_VAR:
  case BTF_KIND_DECL_TAG:
    return 4;
  case BTF_KIND_ARRAY:
    return BTFArraySize;
  case BTF_KIND_PTR:
  case BTF_KIND_FWD:
  case BTF_KIND_TYPEDEF:
  case BTF_KIND_VOLATILE:
  case BTF_KIND_CONST:
  case BTF_KIND_RESTRICT:
  case BTF_KIND_FLOAT:
  case BTF_KIND_TYPE_TAG:
    return 0;
  default:
    return std::nullopt;
  }
}

std::optional<Builtin> integer(unsigned Size, bool Signed,
                               llvm::StringRef Name = {}) {
  switch (Size) {
  case 1:
    if (Name == "char")
      return Builtin::Char;
    return Signed ? Builtin::SChar : Builtin::UChar;
  case 2:
    return Signed ? Builtin::Short : Builtin::UShort;
  case 4:
    return Signed ? Builtin::Int : Builtin::UInt;
  case 8:
    return Signed ? Builtin::LongLong : Builtin::ULongLong;
  case 16:
    return Signed ? Builtin::Int128 : Builtin::UInt128;
  default:
    return std::nullopt;
  }
}

class TableIndex {
protected:
  const Table Input;
  // BTF IDs are dense; zero denotes void. Only named declarations need a
  // name index. Anonymous records and function types are shared by ID.
  std::vector<Entry> Types{{}};
  size_t NameBytes = limits::types::kBTFMaxNameBytes;
  bool Failed = false;

  llvm::StringRef name(uint32_t Off) {
    if (!Off)
      return {};
    if (Off < Input.Strings.size()) {
      auto Tail = Input.Strings.drop_front(Off).take_front(NameBytes + 1);
      size_t N = Tail.find('\0');
      if (N != llvm::StringRef::npos) {
        NameBytes -= N;
        return Tail.take_front(N);
      }
    }
    Failed = true;
    return {};
  }

  bool index() {
    size_t Fields = 0;
    Bytes Data = Input.Types;
    while (!Data.empty()) {
      if (Data.size() < CommonTypeSize ||
          Types.size() > limits::types::kBTFMaxTypes)
        return false;
      const uint32_t Info = readLE<uint32_t>(Data.data() + 4);
      const uint8_t Kind = (Info >> 24) & 31;
      const uint16_t Count = Info & MAX_VLEN;
      const auto Length = payloadBytes(Kind, Count);
      if ((Info & 0x60ff0000) || !Length ||
          *Length > Data.size() - CommonTypeSize ||
          (Fields += Count) > limits::types::kBTFMaxFields)
        return false;
      Types.push_back(
          {name(readLE<uint32_t>(Data.data())), Data.data() + CommonTypeSize,
           readLE<uint32_t>(Data.data() + 8), Count, Kind, bool(Info >> 31)});
      if (Failed)
        return false;
      Data = Data.drop_front(CommonTypeSize + *Length);
    }
    return true;
  }

  bool valid(const Entry &T) {
    const auto Ref = [&](uint32_t ID) { return ID < Types.size(); };
    switch (T.Kind) {
    case BTF_KIND_INT: {
      const auto Bits = T.word(0);
      return integer(T.Value, false).has_value() && (Bits & 255) &&
             ((Bits >> 16) & 255) + (Bits & 255) <= T.Value * 8;
    }
    case BTF_KIND_ARRAY:
      return T.word(0) && Ref(T.word(0)) && Ref(T.word(4));
    case BTF_KIND_ENUM:
    case BTF_KIND_ENUM64:
      return T.Value <= 8 && integer(T.Value, T.Flag).has_value();
    case BTF_KIND_STRUCT:
    case BTF_KIND_UNION:
      for (unsigned I = 0; I < T.Count; ++I) {
        unsigned At = I * BTFMemberSize;
        const uint32_t Bits = T.word(At + 8);
        if (!T.word(At + 4) || !Ref(T.word(At + 4)) ||
            (T.Flag ? (Bits & 0xffffff) + (Bits >> 24) : Bits) >
                uint64_t(T.Value) * 8)
          return false;
      }
      return true;
    case BTF_KIND_FUNC_PROTO:
      for (unsigned I = 0; I < T.Count; ++I) {
        const auto ID = T.word(I * BTFParamSize + 4);
        if (!Ref(ID) || (!ID && I + 1 != T.Count))
          return false;
      }
      return Ref(T.Value);
    case BTF_KIND_DATASEC:
      for (unsigned I = 0; I < T.Count; ++I)
        if (!Ref(T.word(I * BTFDataSecVarSize)))
          return false;
      return true;
    case BTF_KIND_FLOAT:
      return true;
    case BTF_KIND_FWD:
      return T.Value == 0;
    case BTF_KIND_FUNC:
      return Ref(T.Value) && Types[T.Value].Kind == BTF_KIND_FUNC_PROTO;
    default:
      return Ref(T.Value);
    }
  }

  // Follow only the by-value size chain. Pointers break recursion; record
  // sizes are explicit, including for later definitions and empty structs.
  bool fits(uint32_t ID, uint64_t Available, unsigned PointerBytes) const {
    for (unsigned I = 0; I < limits::types::kBTFMaxDepth; ++I) {
      const Entry &T = Types[ID];
      switch (T.Kind) {
      case BTF_KIND_TYPEDEF:
      case BTF_KIND_TYPE_TAG:
      case BTF_KIND_CONST:
      case BTF_KIND_VOLATILE:
      case BTF_KIND_RESTRICT:
        ID = T.Value;
        break;
      case BTF_KIND_ARRAY:
        if (!T.word(8))
          return true;
        Available /= T.word(8);
        ID = T.word(0);
        break;
      case BTF_KIND_PTR:
        return PointerBytes <= Available;
      default:
        return (T.record() || T.enumeration() || T.Kind == BTF_KIND_INT ||
                T.Kind == BTF_KIND_FLOAT) &&
               T.Value <= Available;
      }
    }
    return false;
  }

  uint8_t scalarBytes(uint32_t ID, unsigned PointerBytes,
                      bool Parameter = false) const {
    uint32_t Wrapper = 0;
    for (unsigned Depth = 0; Depth < limits::types::kBTFMaxDepth; ++Depth) {
      const Entry &T = Types[ID];
      switch (T.Kind) {
      case BTF_KIND_CONST:
      case BTF_KIND_VOLATILE:
      case BTF_KIND_RESTRICT:
      case BTF_KIND_TYPEDEF:
      case BTF_KIND_TYPE_TAG:
        ID = T.Value;
        continue;
      case BTF_KIND_STRUCT:
        // SysV AMD64 passes a one-field integer wrapper (e.g. pte_t)
        // in the same carrier as the member. Require an exact fit, not
        // just a record small enough to occupy an eightbyte. Never use
        // this parameter rule to rule out a hidden result pointer.
        if (!Parameter || PointerBytes != 8 || Wrapper || T.Flag ||
            T.Count != 1 || !T.Value || T.Value > PointerBytes || T.word(8))
          return 0;
        Wrapper = T.Value;
        ID = T.word(4);
        continue;
      case BTF_KIND_PTR:
        return !Wrapper || Wrapper == PointerBytes ? PointerBytes : 0;
      case BTF_KIND_INT:
        if (Wrapper &&
            ((T.word(0) & 255) != T.Value * 8 || ((T.word(0) >> 16) & 255)))
          return 0;
        [[fallthrough]];
      case BTF_KIND_ENUM:
      case BTF_KIND_ENUM64:
        return T.Value <= 8 && (!Wrapper || Wrapper == T.Value) ? T.Value : 0;
      default:
        return 0;
      }
    }
    return 0;
  }

public:
  explicit TableIndex(const Table &Input) : Input(Input) {}

  llvm::Error
  indexCalls(llvm::DenseMap<llvm::StringRef, const Entry *> &Functions,
             llvm::DenseMap<llvm::StringRef, const Entry *> &Records) {
    if (!index())
      return llvm::createStringError("invalid or oversized BTF type stream");
    for (uint32_t I = 1; I < Types.size(); ++I) {
      const Entry &T = Types[I];
      if (!valid(T))
        return llvm::createStringError("invalid BTF type %u (kind %u)", I,
                                       unsigned(T.Kind));
      if (!T.Name.empty() &&
          (T.Kind == BTF_KIND_FUNC || T.Kind == BTF_KIND_STRUCT ||
           T.Kind == BTF_KIND_UNION)) {
        auto &Map = T.Kind == BTF_KIND_FUNC ? Functions : Records;
        auto [It, Added] = Map.try_emplace(T.Name, &T);
        if (!Added)
          It->second = nullptr;
      }
    }
    return llvm::Error::success();
  }
};

} // namespace

class BTFIntegerCallIndex final : private TableIndex {
  unsigned PointerBytes;
  llvm::DenseMap<llvm::StringRef, const Entry *> Functions, Records;

  // Older producers encode all definitions as FUNC_STATIC. The ELF
  // owner must also require a unique binding before using a signature.
  const Entry *prototype(const Entry *F) const {
    if (!F || (F->Count != FUNC_GLOBAL && F->Count != FUNC_STATIC) || F->Flag)
      return nullptr;
    return &Types[F->Value];
  }

  const Entry *unqualified(uint32_t ID) const {
    for (unsigned Depth = 0; Depth < limits::types::kBTFMaxDepth; ++Depth) {
      const auto &T = Types[ID];
      switch (T.Kind) {
      case BTF_KIND_CONST:
      case BTF_KIND_VOLATILE:
      case BTF_KIND_RESTRICT:
      case BTF_KIND_TYPEDEF:
      case BTF_KIND_TYPE_TAG:
        ID = T.Value;
        break;
      default:
        return &T;
      }
    }
    return nullptr;
  }

  // A single machine displacement can cross several embedded structs.
  // Descend only through the one by-value field covering the entire load.
  // A pointer ends this displacement; following it takes another LOAD.
  const Entry *pointerMember(const Entry *Record, uint32_t Offset,
                             llvm::StringRef Member = {}) const {
    for (unsigned Depth = 0; Depth < limits::types::kBTFMaxDepth; ++Depth) {
      if (!Record || Record->Kind != BTF_KIND_STRUCT ||
          uint64_t(Offset) + PointerBytes > Record->Value)
        return nullptr;
      const uint64_t Start = uint64_t(Offset) * 8;
      const Entry *Field = nullptr;
      uint32_t Base = 0;
      for (unsigned I = 0; I < Record->Count; ++I) {
        const unsigned At = I * BTFMemberSize;
        const uint32_t Raw = Record->word(At + 8);
        const uint32_t Bits = Record->Flag ? Raw & 0xffffff : Raw;
        if (Bits >= Start + PointerBytes * 8)
          continue;
        if (Record->Flag && (Raw >> 24)) {
          if (Bits + (Raw >> 24) > Start)
            return nullptr;
          continue;
        }
        const uint32_t ID = Record->word(At + 4);
        // A disabled kernel tracker may be an empty struct at the
        // very offset of the next pointer. It occupies no part of the
        // load. Do not exempt flexible arrays or overlapping storage.
        if (Bits == Start) {
          const auto *T = unqualified(ID);
          if (T && T->Kind == BTF_KIND_STRUCT && !T->Count && !T->Value)
            continue;
        }
        if (Bits < Start && fits(ID, (Start - Bits) / 8, PointerBytes))
          continue;
        if (Field || Bits > Start || Bits % 8)
          return nullptr;
        Field = unqualified(ID);
        // An anonymous union may promote a callback from an anonymous
        // struct (sk_buff.destructor). Only an independently named method
        // can select that arm. Do not infer a type from the offset alone.
        if (Field && Field->Kind == BTF_KIND_UNION && !Member.empty() &&
            !Record->word(At) && Field->Name.empty()) {
          const Entry *Arm = nullptr;
          if (Field->Value > Record->Value - Bits / 8)
            return nullptr;
          for (unsigned J = 0; J < Field->Count; ++J) {
            const unsigned Pos = J * BTFMemberSize;
            if (Field->word(Pos))
              continue;
            const auto *T = unqualified(Field->word(Pos + 4));
            if (Arm || Field->word(Pos + 8) || !T || !T->Name.empty() ||
                T->Kind != BTF_KIND_STRUCT || T->Value > Field->Value)
              return nullptr;
            Arm = T;
          }
          Field = Arm;
        }
        if (Field && Field->Kind == BTF_KIND_PTR && !Member.empty()) {
          // Compare a bounded literal including its terminator. Index
          // queries must not consume the reader's mutable string budget.
          const auto Name = Record->word(At);
          if (Name >= Input.Strings.size())
            return nullptr;
          const auto Tail = Input.Strings.drop_front(Name);
          if (Tail.size() <= Member.size() || Tail[Member.size()] ||
              !Tail.starts_with(Member))
            return nullptr;
        }
        Base = Bits / 8;
        if (!Field || (Field->Kind != BTF_KIND_PTR &&
                       (Field->Kind != BTF_KIND_STRUCT ||
                        Field->Value > Record->Value - Base)))
          return nullptr;
      }
      if (!Field)
        return nullptr;
      Offset -= Base;
      if (Field->Kind == BTF_KIND_PTR)
        return Offset ? nullptr : Field;
      Record = Field;
    }
    return nullptr;
  }

  bool signature(const Entry &Proto, llvm::SmallVectorImpl<uint16_t> &Widths,
                 bool &Variadic) const {
    // A returned record could insert an implicit result pointer.
    if (Proto.Flag || (Proto.Value && !scalarBytes(Proto.Value, PointerBytes)))
      return false;
    Widths.clear();
    Variadic = Proto.Count && !Proto.word((Proto.Count - 1) * BTFParamSize + 4);
    const unsigned Fixed = Proto.Count - unsigned(Variadic);
    for (unsigned I = 0; I < Fixed; ++I) {
      const auto Bytes =
          scalarBytes(Proto.word(I * BTFParamSize + 4), PointerBytes,
                      /*Parameter=*/true);
      if (!Bytes)
        return false;
      Widths.push_back(Bytes);
    }
    return !Variadic || Fixed;
  }

public:
  BTFIntegerCallIndex(const Table &Input, unsigned PointerBytes)
      : TableIndex(Input), PointerBytes(PointerBytes) {}

  llvm::Error build() { return indexCalls(Functions, Records); }

  void visit(BTFIntegerFunctionVisitor Visit) const {
    llvm::SmallVector<uint16_t, 8> Widths;
    bool Variadic;
    for (const auto &[Name, F] : Functions)
      if (const auto *Proto = prototype(F);
          Proto && signature(*Proto, Widths, Variadic))
        Visit(Name, Widths, Variadic);
  }

  bool hasRecordReceiver(llvm::StringRef Function,
                         unsigned RegisterCount) const {
    const auto *Proto = prototype(Functions.lookup(Function));
    if (!Proto || !Proto->Count || Proto->Count > RegisterCount)
      return false;
    const auto *First = unqualified(Proto->word(4));
    if (!First || First->Kind != BTF_KIND_PTR)
      return false;
    const auto *Record = unqualified(First->Value);
    llvm::SmallVector<uint16_t, 6> Widths;
    bool Variadic;
    return Record && Record->Kind == BTF_KIND_STRUCT &&
           signature(*Proto, Widths, Variadic) && !Variadic;
  }

  bool hasFunction(llvm::StringRef Name) const {
    return Functions.contains(Name);
  }

  enum class Source { Owner, Guard, Peer };

  const Entry *parameter(const Entry *Owner, unsigned Parameter,
                         unsigned RegisterCount, Source From) const {
    // Only the prefix through the root selects its register. An aggregate
    // after it cannot shift that register; an implicit result pointer can.
    // A variadic owner may dispatch via a named parameter (e.g. a logger
    // forwarding a va_list). Never treat the ellipsis as a parameter, or
    // use a variadic owner as a matching peer or guard prototype.
    if (!Owner || Owner->Flag || Parameter >= Owner->Count ||
        Parameter >= RegisterCount ||
        (Owner->Value && !scalarBytes(Owner->Value, PointerBytes)) ||
        (From != Source::Owner &&
         !Owner->word((Owner->Count - 1) * BTFParamSize + 4)))
      return nullptr;
    for (unsigned I = 0; I < Parameter; ++I)
      if (!scalarBytes(Owner->word(I * BTFParamSize + 4), PointerBytes,
                       /*Parameter=*/true))
        return nullptr;
    return unqualified(Owner->word(Parameter * BTFParamSize + 4));
  }

  std::optional<BTFIntegerCallback>
  containerCallback(llvm::StringRef Caller, unsigned Parameter,
                    llvm::StringRef Receiver, llvm::StringRef LinkName,
                    llvm::StringRef Container, uint32_t Field,
                    uint32_t Distance, unsigned Limit) const {
    const auto *Arg = parameter(prototype(Functions.lookup(Caller)), Parameter,
                                Limit, Source::Owner);
    const auto *Object = Records.lookup(Receiver);
    const auto *Table = Records.lookup(Container);
    if (!Arg || Arg->Kind != BTF_KIND_PTR || !Object ||
        unqualified(Arg->Value) != Object || !Table ||
        Table->Kind != BTF_KIND_STRUCT || Distance < PointerBytes)
      return std::nullopt;
    const auto *Link = pointerMember(Object, Field, LinkName);
    const auto *Base = Link ? unqualified(Link->Value) : nullptr;
    if (!Base || Base->Kind != BTF_KIND_STRUCT || !Base->Value)
      return std::nullopt;
    std::optional<uint32_t> Offset;
    for (unsigned I = 0; I < Table->Count; ++I) {
      const auto At = I * BTFMemberSize;
      if (unqualified(Table->word(At + 4)) != Base)
        continue;
      const auto Bits = Table->word(At + 8);
      if (Offset || (Table->Flag && Bits >> 24) || Bits % 8 ||
          Bits / 8 < Distance || Bits / 8 > Table->Value ||
          Base->Value > Table->Value - Bits / 8)
        return std::nullopt;
      Offset = Bits / 8;
    }
    if (!Offset)
      return std::nullopt;
    const auto *Method = pointerMember(Table, *Offset - Distance);
    const auto *P = Method ? unqualified(Method->Value) : nullptr;
    if (!P || P->Kind != BTF_KIND_FUNC_PROTO || !P->Count ||
        unqualified(P->word(4)) != Arg)
      return std::nullopt;
    return callbackSignature(P, Limit, /*Member=*/true);
  }

  std::optional<BTFIntegerCallback> callback(llvm::StringRef Caller,
                                             unsigned Parameter,
                                             llvm::ArrayRef<uint32_t> Offsets,
                                             unsigned RegisterCount,
                                             Source From) const {
    const Entry *Owner = prototype(Functions.lookup(Caller));
    const Entry *T = parameter(Owner, Parameter, RegisterCount, From);
    for (uint32_t Offset : Offsets) {
      if (!T || T->Kind != BTF_KIND_PTR)
        return std::nullopt;
      T = pointerMember(unqualified(T->Value), Offset);
    }
    if (!T || T->Kind != BTF_KIND_PTR)
      return std::nullopt;
    const Entry *P = unqualified(T->Value);
    auto Out = callbackSignature(P, RegisterCount, !Offsets.empty());
    if (!Out)
      return std::nullopt;
    // A guarded alternative must have the very same prototype as the
    // member. Equal widths alone cannot identify a receiver type.
    if (From == Source::Peer && (!P->Count || P->word(4) != Owner->word(4)))
      return std::nullopt;
    if (From == Source::Guard) {
      if (P->Count != Owner->Count || P->Value != Owner->Value)
        return std::nullopt;
      for (unsigned I = 0; I < P->Count; ++I) {
        const unsigned At = I * BTFParamSize + 4;
        if (P->word(At) != Owner->word(At))
          return std::nullopt;
      }
    }
    return Out;
  }

  std::optional<BTFIntegerCallback>
  definitionCallback(llvm::StringRef Name, llvm::ArrayRef<uint32_t> Offsets,
                     unsigned Limit) const {
    const auto *Proto = prototype(Functions.lookup(Name));
    if (Offsets.empty())
      return callbackSignature(Proto, Limit, /*Member=*/false);
    if (!Proto || Proto->Flag)
      return std::nullopt;
    const auto *Result = unqualified(Proto->Value);
    if (!Result || Result->Kind != BTF_KIND_PTR)
      return std::nullopt;
    return memberCallback(unqualified(Result->Value), Offsets, Limit);
  }

  std::optional<BTFIntegerCallback>
  recordCallback(llvm::StringRef Name, uint32_t Size,
                 llvm::ArrayRef<uint32_t> Offsets,
                 unsigned RegisterCount) const {
    const Entry *Record = Records.lookup(Name);
    if (!Record || Record->Value != Size || Offsets.empty())
      return std::nullopt;
    return memberCallback(Record, Offsets, RegisterCount);
  }

  std::optional<BTFIntegerCallback>
  namedCallback(llvm::StringRef Name, llvm::ArrayRef<uint32_t> Offsets,
                llvm::StringRef Member, unsigned Limit) const {
    if (Offsets.empty() || Member.empty())
      return std::nullopt;
    return memberCallback(Records.lookup(Name), Offsets, Limit, Member);
  }

private:
  std::optional<BTFIntegerCallback>
  memberCallback(const Entry *Record, llvm::ArrayRef<uint32_t> Offsets,
                 unsigned RegisterCount, llvm::StringRef Member = {}) const {
    for (auto [I, Offset] : llvm::enumerate(Offsets)) {
      const Entry *Field = pointerMember(
          Record, Offset, I + 1 == Offsets.size() ? Member : llvm::StringRef{});
      if (!Field)
        return std::nullopt;
      Record = unqualified(Field->Value);
    }
    return callbackSignature(Record, RegisterCount, /*Member=*/true);
  }

  std::optional<BTFIntegerCallback>
  callbackSignature(const Entry *P, unsigned RegisterCount, bool Member) const {
    BTFIntegerCallback Out;
    bool Variadic;
    // A typed member can explicitly point to int (*)(void) or
    // void (*)(void). Unlike a named assembly placeholder, that prototype
    // belongs to the field. A trailing type-zero parameter is still an
    // ellipsis and must not authorize a nullary call.
    if (!P || P->Kind != BTF_KIND_FUNC_PROTO || (!P->Count && !Member) ||
        P->Count > RegisterCount || !signature(*P, Out.Widths, Variadic) ||
        Variadic)
      return std::nullopt;
    Out.ResultBytes = scalarBytes(P->Value, PointerBytes);
    return Out;
  }
};

namespace {
class Reader : private TableIndex {
  TypeLibrary &Library;
  BTFTypeImportStats Stats;
  std::vector<TypeExprRef> Cache;
  std::vector<uint8_t> Active;
  llvm::StringMap<uint32_t> Names;
  std::vector<LocalType> Declarations;
  std::vector<uint32_t> IDs;

  void declare(uint32_t ID, TypeKind Kind) {
    const Entry &T = Types[ID];
    auto [It, Inserted] = Names.try_emplace(T.Name, IDs.size());
    if (!Inserted) {
      const uint32_t Index = It->getValue();
      const uint32_t Old = IDs[Index];
      if (T.Kind == BTF_KIND_TYPEDEF && T.Value == Old) {
        Declarations[Index].TypedefNamed = true;
        Cache[ID] = Cache[Old];
        return;
      }
      if (T.Kind == BTF_KIND_FWD && Cache[Old]->NamedKind == Kind) {
        Cache[ID] = Cache[Old];
        return;
      }
      // C tags from distinct translation units can share a name but not
      // a layout. Keep each edge bound to its own ID, even through pointers.
      Stats.Conflicts.push_back(T.Name.str());
      std::string Unique = (T.Name + "__btf_" + llvm::Twine(ID)).str();
      auto Result = Names.try_emplace(Unique, IDs.size());
      if (!Result.second) {
        Failed = true;
        return;
      }
      It = Result.first;
    }
    LocalType &Local = Declarations.emplace_back();
    IDs.push_back(ID);
    Local.Name = It->getKey().str();
    Local.Origin = TypeOrigin::BTF;
    Local.Kind = Kind;
    Cache[ID] = makeNamed(Local.Name, Kind);
  }

  TypeExprRef memberRecord(const Entry &T, unsigned Depth) {
    auto R = std::make_shared<RecordDef>();
    R->Union = T.Kind == BTF_KIND_UNION;
    R->Size = T.Value;
    R->Members.reserve(T.Count);
    for (unsigned I = 0; I < T.Count; ++I) {
      const unsigned At = I * BTFMemberSize;
      const uint32_t ID = T.word(At + 4), Bits = T.word(At + 8);
      Member &M = R->Members.emplace_back();
      M.Name = name(T.word(At)).str();
      M.Type = expression(ID, Depth + 1);
      if (!M.Type || Failed)
        return {};
      M.BitOffset = T.Flag ? Bits & 0xffffff : Bits;
      M.BitWidth = T.Flag ? Bits >> 24 : 0;
      // Older BTF can carry a bit-field width on the integer itself.
      const Entry &Field = Types[ID];
      if (!T.Flag && Field.Kind == BTF_KIND_INT &&
          (Field.word(0) & 255) != Field.Value * 8) {
        M.BitOffset += (Field.word(0) >> 16) & 255;
        M.BitWidth = Field.word(0) & 255;
      }
      if (!M.BitWidth) {
        if (!fits(ID, (R->Size * 8 - M.BitOffset) / 8,
                  pointerBytes(Library.dataModel())))
          return {};
        continue;
      }
      const Entry *Base = &Field;
      for (unsigned J = 0;
           J < limits::types::kBTFMaxDepth &&
           (Base->Kind == BTF_KIND_TYPEDEF || Base->Kind == BTF_KIND_CONST ||
            Base->Kind == BTF_KIND_VOLATILE || Base->Kind == BTF_KIND_TYPE_TAG);
           ++J)
        Base = &Types[Base->Value];
      if ((Base->Kind != BTF_KIND_INT && !Base->enumeration()) ||
          M.BitWidth > Base->Value * 8 ||
          M.BitOffset + M.BitWidth > R->Size * 8)
        return {};
      const uint32_t Unit = Base->Value * 8;
      M.StorageBitOffset = M.BitOffset / Unit * Unit;
      if (M.BitOffset + M.BitWidth > M.StorageBitOffset + Unit)
        M.StorageBitOffset = M.BitOffset / 8 * 8;
    }
    return makeRecord(std::move(R));
  }

  TypeExprRef enumeration(const Entry &T) {
    auto E = std::make_shared<EnumDef>();
    const bool Wide = T.Kind == BTF_KIND_ENUM64;
    E->Underlying = *integer(T.Value, T.Flag);
    E->Values.reserve(T.Count);
    for (unsigned I = 0; I < T.Count; ++I) {
      unsigned At = I * (Wide ? BTFEnum64Size : BTFEnumSize);
      uint64_t Value = T.word(At + 4);
      if (Wide)
        Value |= uint64_t(T.word(At + 8)) << 32;
      E->Values.push_back({name(T.word(At)).str(), Value, {}});
    }
    return makeEnum(std::move(E));
  }

  TypeExprRef build(const Entry &T, unsigned Depth) {
    switch (T.Kind) {
    case BTF_KIND_INT: {
      if ((T.word(0) & (4u << 24)) && T.Value == 1)
        return makeBuiltin(Builtin::Bool);
      const bool Signed = T.word(0) & (1u << 24);
      if (T.Value == Library.builtinBytes(Builtin::Long) &&
          (T.Name == "long" || T.Name == "long int" ||
           T.Name == "unsigned long" || T.Name == "long unsigned int"))
        return makeBuiltin(Signed ? Builtin::Long : Builtin::ULong);
      return makeBuiltin(*integer(T.Value, Signed, T.Name));
    }
    case BTF_KIND_FLOAT:
      if (T.Value == 4)
        return makeBuiltin(Builtin::Float);
      if (T.Value == 8)
        return makeBuiltin(Builtin::Double);
      if (T.Value == Library.builtinBytes(Builtin::LongDouble))
        return makeBuiltin(Builtin::LongDouble);
      return {};
    case BTF_KIND_STRUCT:
    case BTF_KIND_UNION:
      return memberRecord(T, Depth);
    case BTF_KIND_ENUM:
    case BTF_KIND_ENUM64:
      return enumeration(T);
    case BTF_KIND_ARRAY:
      if (auto E = expression(T.word(0), Depth + 1))
        return makeArray(std::move(E), T.word(8));
      return {};
    case BTF_KIND_PTR:
      if (auto E = expression(T.Value, Depth + 1))
        return makePointer(std::move(E), pointerBytes(Library.dataModel()));
      return {};
    case BTF_KIND_CONST:
    case BTF_KIND_VOLATILE:
      if (auto E = expression(T.Value, Depth + 1))
        return qualified(std::move(E), T.Kind == BTF_KIND_CONST,
                         T.Kind == BTF_KIND_VOLATILE);
      return {};
    case BTF_KIND_RESTRICT:
    case BTF_KIND_TYPE_TAG:
    case BTF_KIND_TYPEDEF:
      return expression(T.Value, Depth + 1);
    case BTF_KIND_FUNC_PROTO: {
      auto F = std::make_shared<FunctionDef>();
      F->Return = expression(T.Value, Depth + 1);
      if (!F->Return)
        return {};
      F->Params.reserve(T.Count);
      for (unsigned I = 0; I < T.Count; ++I) {
        const uint32_t ID = T.word(I * BTFParamSize + 4);
        if (!ID) {
          F->Variadic = true;
          break;
        }
        auto P = expression(ID, Depth + 1);
        if (!P)
          return {};
        F->Params.push_back(
            {name(T.word(I * BTFParamSize)).str(), std::move(P)});
      }
      return makeFunction(std::move(F));
    }
    default:
      return {};
    }
  }

  TypeExprRef expression(uint32_t ID, unsigned Depth) {
    if (Cache[ID])
      return Cache[ID];
    if (Depth > limits::types::kBTFMaxDepth || Active[ID])
      return {};
    Active[ID] = true;
    Cache[ID] = build(Types[ID], Depth);
    Active[ID] = false;
    return Cache[ID];
  }

public:
  Reader(const Table &Input, TypeLibrary &Library)
      : TableIndex(Input), Library(Library) {}

  llvm::Expected<BTFTypeImportStats> run() {
    if (!index())
      return llvm::createStringError("invalid or oversized BTF type stream");
    Cache.resize(Types.size());
    Active.resize(Types.size());
    Cache[0] = makeBuiltin(Builtin::Void);
    for (uint32_t I = 1; I < Types.size(); ++I) {
      const Entry &T = Types[I];
      if (!valid(T))
        return llvm::createStringError("invalid BTF type %u (kind %u)", I,
                                       unsigned(T.Kind));
      // Prefer the full record for unqualified layout queries, even if
      // an unrelated enum in another unit used the tag first.
      if (!T.Name.empty() && T.record())
        declare(I,
                T.Kind == BTF_KIND_UNION ? TypeKind::Union : TypeKind::Struct);
    }
    for (uint32_t I = 1; I < Types.size(); ++I) {
      const Entry &T = Types[I];
      if (T.enumeration() && !T.Name.empty())
        declare(I, TypeKind::Enum);
    }
    for (uint32_t I = 1; I < Types.size(); ++I) {
      const Entry &T = Types[I];
      if (T.Kind == BTF_KIND_FWD && !T.Name.empty())
        declare(I, T.Flag ? TypeKind::Union : TypeKind::Struct);
    }
    for (uint32_t I = 1; I < Types.size(); ++I) {
      const Entry &T = Types[I];
      if (T.Kind == BTF_KIND_TYPEDEF && !T.Name.empty())
        declare(I, TypeKind::Typedef);
    }
    for (size_t I = 0; I < Declarations.size(); ++I) {
      auto &Local = Declarations[I];
      const Entry &T = Types[IDs[I]];
      if (T.Kind == BTF_KIND_FWD) {
        auto Forward = std::make_shared<RecordDef>();
        Forward->Union = T.Flag;
        Forward->Defined = false;
        Local.Record = std::move(Forward);
        ++Stats.DeclaredOnly;
        continue;
      }
      auto Body = build(T, 0);
      if (!Body || Failed)
        return llvm::createStringError("unrepresentable BTF definition %u (%s)",
                                       IDs[I], Local.Name.c_str());
      Local.TypedefNamed |= T.Kind == BTF_KIND_TYPEDEF;
      if (Body->Kind == TypeExprKind::Record && !Body->Const &&
          !Body->Volatile) {
        Local.Record = Body->Record;
        Local.Kind = Local.Record->Union ? TypeKind::Union : TypeKind::Struct;
        if (Local.Record->Union)
          ++Stats.Unions;
        else
          ++Stats.Structs;
      } else if (Body->Kind == TypeExprKind::Enum && !Body->Const &&
                 !Body->Volatile) {
        Local.Enum = Body->Enum;
        Local.Kind = TypeKind::Enum;
        ++Stats.Enums;
      } else {
        Local.Target = std::move(Body);
      }
    }
    if (Failed)
      return llvm::createStringError("invalid BTF type name");
    for (auto &Local : Declarations)
      Library.define(std::move(Local));
    return std::move(Stats);
  }
};

} // namespace

llvm::Error visitBTFIntegerFunctions(Bytes Data, unsigned PointerBytes,
                                     BTFIntegerFunctionVisitor Visit) {
  auto Index = indexBTFIntegerCalls(Data, PointerBytes);
  if (!Index)
    return Index.takeError();
  (*Index)->visit(Visit);
  return llvm::Error::success();
}

llvm::Expected<std::shared_ptr<const BTFIntegerCallIndex>>
indexBTFIntegerCalls(Bytes Data, unsigned PointerBytes) {
  const auto Input = tableAt(Data);
  if (!Input || (PointerBytes != 4 && PointerBytes != 8))
    return llvm::createStringError("invalid .BTF header or pointer width");
  auto Index = std::make_shared<BTFIntegerCallIndex>(*Input, PointerBytes);
  if (auto Error = Index->build())
    return Error;
  return Index;
}

std::optional<BTFIntegerCallback>
btfDefinitionCallback(const BTFIntegerCallIndex &Index,
                      llvm::StringRef Function,
                      llvm::ArrayRef<uint32_t> ResultOffsets, unsigned Limit) {
  return Index.definitionCallback(Function, ResultOffsets, Limit);
}

std::optional<BTFIntegerCallback>
btfIntegerCallback(const BTFIntegerCallIndex &Index, llvm::StringRef Caller,
                   unsigned Parameter, llvm::ArrayRef<uint32_t> Offsets,
                   unsigned RegisterCount) {
  return Index.callback(Caller, Parameter, Offsets, RegisterCount,
                        BTFIntegerCallIndex::Source::Owner);
}

std::optional<BTFIntegerCallback>
btfContainerCallback(const BTFIntegerCallIndex &Index, llvm::StringRef Caller,
                     unsigned Parameter, llvm::StringRef Receiver,
                     llvm::StringRef LinkName, llvm::StringRef Container,
                     uint32_t Field, uint32_t Distance, unsigned Limit) {
  return Index.containerCallback(Caller, Parameter, Receiver, LinkName,
                                 Container, Field, Distance, Limit);
}

std::optional<BTFIntegerCallback>
btfRecordCallback(const BTFIntegerCallIndex &Index, llvm::StringRef Record,
                  uint32_t Size, uint32_t Offset, unsigned RegisterCount) {
  return Index.recordCallback(Record, Size, Offset, RegisterCount);
}

std::optional<BTFIntegerCallback>
btfRecordCallback(const BTFIntegerCallIndex &Index, llvm::StringRef Record,
                  uint32_t Size, llvm::ArrayRef<uint32_t> Offsets,
                  unsigned RegisterCount) {
  return Index.recordCallback(Record, Size, Offsets, RegisterCount);
}

std::optional<BTFIntegerCallback>
btfNamedCallback(const BTFIntegerCallIndex &Index, llvm::StringRef Record,
                 llvm::ArrayRef<uint32_t> Offsets, llvm::StringRef Member,
                 unsigned RegisterCount) {
  return Index.namedCallback(Record, Offsets, Member, RegisterCount);
}

bool btfHasRecordReceiver(const BTFIntegerCallIndex &Index,
                          llvm::StringRef Function, unsigned RegisterCount) {
  return Index.hasRecordReceiver(Function, RegisterCount);
}

std::optional<BTFIntegerCallback>
btfForwardedCallback(const BTFIntegerCallIndex &Index, llvm::StringRef Caller,
                     llvm::StringRef Peer, llvm::ArrayRef<uint32_t> Offsets,
                     unsigned RegisterCount) {
  if (Index.hasFunction(Caller) || Offsets.empty() ||
      !Index.hasRecordReceiver(Peer, RegisterCount))
    return std::nullopt;
  return Index.callback(Peer, 0, Offsets, RegisterCount,
                        BTFIntegerCallIndex::Source::Peer);
}

std::optional<BTFIntegerCallback>
btfGuardedSelfCallback(const BTFIntegerCallIndex &Index, llvm::StringRef Guard,
                       unsigned Receiver, uint32_t Offset,
                       unsigned RegisterCount) {
  return Index.callback(Guard, Receiver, {Offset}, RegisterCount,
                        BTFIntegerCallIndex::Source::Guard);
}

llvm::Expected<BTFTypeImportStats> importBTFTypes(Bytes Data, TypeLibrary &Into,
                                                  bool FlatImage) {
  std::optional<Table> Input;
  if (!FlatImage) {
    Input = tableAt(Data);
    if (!Input)
      return llvm::createStringError("invalid .BTF header");
  } else {
    const llvm::StringRef Raw(reinterpret_cast<const char *>(Data.data()),
                              Data.size());
    const llvm::StringRef Magic("\x9f\xeb\x01\x00", 4);
    for (size_t Pos = Raw.find(Magic); Pos != llvm::StringRef::npos;
         Pos = Raw.find(Magic, Pos + 4)) {
      if (auto Candidate = tableAt(Data.drop_front(Pos))) {
        if (Input)
          return llvm::createStringError("ambiguous embedded BTF tables");
        Input = Candidate;
      }
    }
    if (!Input)
      return BTFTypeImportStats{};
  }
  return Reader(*Input, Into).run();
}

} // namespace neverd::types
