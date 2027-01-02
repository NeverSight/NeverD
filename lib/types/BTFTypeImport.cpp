//===- BTFTypeImport.cpp - Local types from Linux BTF ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/types/BTFTypeImport.h"

#include "neverd/support/BTFTable.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/ByteScan.h"
#include "neverd/types/BTFKernelInfo.h"
#include "neverd/types/Limits.h"
#include "neverd/types/LocalTypes.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/BitVector.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/DebugInfo/BTF/BTF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/Error.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd::types {
namespace {

using namespace llvm::BTF;
using Bytes = llvm::ArrayRef<uint8_t>;

using btf::Table;
using btf::tableAt;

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

  bool signedInteger() const {
    const uint32_t Bits = word(0);
    // Some kernel producers omit the encoding flags on the complete
    // one-byte C type "signed char". Plain "char" has no such guarantee.
    return (Bits & (1u << 24)) ||
           (Value == 1 && Bits == 8 && Name == "signed char");
  }

  bool record() const {
    return Kind == BTF_KIND_STRUCT || Kind == BTF_KIND_UNION;
  }
  bool enumeration() const {
    return Kind == BTF_KIND_ENUM || Kind == BTF_KIND_ENUM64;
  }
  // GCC can emit an incomplete enum in a callback prototype. Its ID and
  // tag are meaningful, but its storage width is unknown.
  bool forwardEnum() const {
    return Kind == BTF_KIND_ENUM && !Value && !Count && !Flag && !Name.empty();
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

// Entries stay at fixed addresses once the stream has been indexed.
// Store just the address in each bucket. Lookup by a borrowed spelling
// uses the same hash and still compares every byte of the name.
struct FunctionNameInfo : llvm::DenseMapInfo<const Entry *> {
  static bool valid(const Entry *T) {
    return T != getEmptyKey() && T != getTombstoneKey();
  }
  static unsigned getHashValue(llvm::StringRef Name) {
    return llvm::DenseMapInfo<llvm::StringRef>::getHashValue(Name);
  }
  static unsigned getHashValue(const Entry *T) { return getHashValue(T->Name); }
  static bool isEqual(llvm::StringRef Name, const Entry *T) {
    return valid(T) && Name == T->Name;
  }
  static bool isEqual(const Entry *A, const Entry *B) {
    return A == B || (valid(A) && valid(B) && A->Name == B->Name);
  }
};
using FunctionNames = llvm::DenseSet<const Entry *, FunctionNameInfo>;

class TableIndex {
protected:
  const Table Input;
  // BTF IDs are dense; zero denotes void. Only named declarations need a
  // name index. Anonymous records and function types are shared by ID.
  std::vector<Entry> Types{{}};
  size_t NameBytes = limits::types::kBTFMaxNameBytes;
  bool Failed = false;

  llvm::StringRef name(uint32_t Off, llvm::StringRef Extension = {}) {
    if (!Off)
      return {};
    llvm::StringRef Strings = Input.Strings;
    if (Off >= Strings.size()) {
      Off -= Strings.size();
      Strings = Extension;
    }
    if (Off < Strings.size()) {
      auto Tail = Strings.drop_front(Off).take_front(NameBytes + 1);
      size_t N = Tail.find('\0');
      if (N != llvm::StringRef::npos) {
        NameBytes -= N;
        return Tail.take_front(N);
      }
    }
    Failed = true;
    return {};
  }

  bool index(Bytes Data, size_t &Fields, llvm::StringRef Extension = {}) {
    // Both base and split tables share the type budget. Reserve only
    // for records that could fit in this span, including the void entry
    // already present in the combined index.
    const size_t Remaining = 1 + limits::types::kBTFMaxTypes - Types.size();
    Types.reserve(Types.size() +
                  std::min(Data.size() / CommonTypeSize, Remaining));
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
      Types.push_back({name(readLE<uint32_t>(Data.data()), Extension),
                       Data.data() + CommonTypeSize,
                       readLE<uint32_t>(Data.data() + 8), Count, Kind,
                       bool(Info >> 31)});
      if (Failed)
        return false;
      Data = Data.drop_front(CommonTypeSize + *Length);
    }
    return true;
  }

  bool valid(const Entry &T, size_t End, bool StandaloneModule = false) {
    // Only pointers and prototype declarations can name an incomplete
    // enum directly. Require a complete type for storage and aliases.
    const auto Ref = [&](uint32_t ID) {
      return ID < End && (!StandaloneModule || !Types[ID].forwardEnum());
    };
    switch (T.Kind) {
    case BTF_KIND_INT: {
      const auto Bits = T.word(0);
      return integer(T.Value, false).has_value() && (Bits & 255) &&
             ((Bits >> 16) & 255) + (Bits & 255) <= T.Value * 8;
    }
    case BTF_KIND_ARRAY:
      return T.word(0) && Ref(T.word(0)) && Ref(T.word(4));
    case BTF_KIND_ENUM:
      if (StandaloneModule && T.forwardEnum())
        return true;
      [[fallthrough]];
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
        if (ID >= End || (!ID && I + 1 != T.Count))
          return false;
      }
      return T.Value < End;
    case BTF_KIND_PTR:
      return T.Value < End;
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

  // Older producers encode all definitions as FUNC_STATIC. The ELF
  // owner must also require a unique binding before using a signature.
  const Entry *prototype(const Entry *F) const {
    if (!F || (F->Count != FUNC_GLOBAL && F->Count != FUNC_STATIC) || F->Flag)
      return nullptr;
    return &Types[F->Value];
  }

  struct Qualifiers {
    bool Const = false;
    bool Volatile = false;
  };

  const Entry *unqualified(uint32_t ID, Qualifiers *Q = nullptr) const {
    for (unsigned Depth = 0; Depth < limits::types::kBTFMaxDepth; ++Depth) {
      const auto &T = Types[ID];
      switch (T.Kind) {
      case BTF_KIND_CONST:
      case BTF_KIND_VOLATILE:
      case BTF_KIND_RESTRICT:
      case BTF_KIND_TYPEDEF:
      case BTF_KIND_TYPE_TAG:
        if (Q) {
          Q->Const |= T.Kind == BTF_KIND_CONST;
          Q->Volatile |= T.Kind == BTF_KIND_VOLATILE;
        }
        ID = T.Value;
        break;
      default:
        return &T;
      }
    }
    return nullptr;
  }

public:
  explicit TableIndex(const Table &Input) : Input(Input) {}

  // Only use a unique definition from the fully validated linked table.
  // The compact form takes a bitmap and two counts. The older form takes
  // two bitmaps and four words, including an invert mask and a byte swap flag.
  std::optional<unsigned> nextBitArgs(unsigned WordBytes) const {
    const Entry *Function = nullptr;
    for (const Entry &T : Types) {
      if (T.Kind != BTF_KIND_FUNC || T.Name != "_find_next_bit")
        continue;
      if (Function)
        return std::nullopt;
      Function = &T;
    }
    const auto *Proto = prototype(Function);
    if (!Proto || Proto->Flag || (Proto->Count != 3 && Proto->Count != 6))
      return std::nullopt;
    auto IsWord = [&](const Entry *Type) {
      return Type && Type->Kind == BTF_KIND_INT && !Type->Flag &&
             !Type->Count && Type->Value == WordBytes &&
             Type->word(0) == WordBytes * 8;
    };
    if (!IsWord(unqualified(Proto->Value)))
      return std::nullopt;
    const unsigned Maps = Proto->Count == 3 ? 1 : 2;
    for (unsigned I = 0; I < Proto->Count; ++I) {
      const Entry *Type = unqualified(Proto->word(I * BTFParamSize + 4));
      if (I < Maps) {
        if (!Type || Type->Kind != BTF_KIND_PTR || Type->Flag || Type->Count)
          return std::nullopt;
        Type = unqualified(Type->Value);
      }
      if (!IsWord(Type))
        return std::nullopt;
    }
    return Proto->Count;
  }

  llvm::Expected<std::optional<BTFDataSection>>
  dataSection(llvm::StringRef Name) {
    size_t Fields = 0;
    if (!index(Input.Types, Fields))
      return llvm::createStringError("invalid or oversized BTF type stream");
    std::optional<BTFDataSection> Result;
    for (size_t I = 1; I < Types.size(); ++I) {
      const Entry &T = Types[I];
      if (!valid(T, Types.size()))
        return llvm::createStringError("invalid BTF reference in type %zu", I);
      if (T.Kind != BTF_KIND_DATASEC || T.Name != Name)
        continue;
      if (Result || T.Flag || !T.Value)
        return llvm::createStringError("ambiguous or unlinked BTF DATASEC");
      auto &Section = Result.emplace();
      Section.Size = T.Value;
      Section.Variables.reserve(T.Count);
      for (unsigned J = 0; J < T.Count; ++J) {
        const unsigned At = J * BTFDataSecVarSize;
        const Entry &Var = Types[T.word(At)];
        const uint32_t Offset = T.word(At + 4), Size = T.word(At + 8);
        if (Var.Kind != BTF_KIND_VAR || Var.Name.empty() || Var.Count ||
            Var.Flag || !Var.Value || Var.word(0) > VAR_GLOBAL_ALLOCATED ||
            !Size || Offset >= Section.Size || Size > Section.Size - Offset)
          return llvm::createStringError("invalid BTF DATASEC variable");
        Section.Variables.push_back({Var.Name, Offset, Size});
      }
      // Multiple symbols can name one variable at the ELF level. Ambiguous
      // BTF storage cannot establish an exact span for any such alias.
      llvm::sort(Section.Variables, [](const auto &A, const auto &B) {
        return A.Offset < B.Offset;
      });
      uint32_t End = 0;
      for (const auto &V : Section.Variables) {
        if (V.Offset < End)
          return llvm::createStringError("overlapping BTF DATASEC variables");
        End = V.Offset + V.Size;
      }
    }
    return Result;
  }

  llvm::Error
  indexCalls(FunctionNames &Functions,
             llvm::DenseMap<llvm::StringRef, const Entry *> &Records,
             llvm::BitVector &UniqueFunctions,
             llvm::SmallVectorImpl<const Entry *> &Repeated) {
    size_t Fields = 0;
    if (!index(Input.Types, Fields))
      return llvm::createStringError("invalid or oversized BTF type stream");
    // The stream is already visited for reference validation. Count
    // nonempty declaration names here, so growth does not repeatedly
    // hash long strings or move all the earlier declarations.
    size_t FunctionCount = 0, RecordCount = 0;
    for (uint32_t I = 1; I < Types.size(); ++I) {
      const Entry &T = Types[I];
      if (!valid(T, Types.size()))
        return llvm::createStringError("invalid BTF type %u (kind %u)", I,
                                       unsigned(T.Kind));
      if (!T.Name.empty()) {
        FunctionCount += T.Kind == BTF_KIND_FUNC;
        RecordCount += T.Kind == BTF_KIND_STRUCT || T.Kind == BTF_KIND_UNION;
      }
    }
    UniqueFunctions.resize(Types.size());
    Functions.reserve(FunctionCount);
    Records.reserve(RecordCount);
    for (const Entry &T : Types) {
      if (T.Name.empty())
        continue;
      if (T.Kind == BTF_KIND_FUNC) {
        // Keep the first entry as the name key even when the name is
        // ambiguous. All later occurrences clear the same unique bit.
        auto [It, Added] = Functions.insert(&T);
        if (Added)
          UniqueFunctions.set(&T - Types.data());
        else
          UniqueFunctions.reset(*It - Types.data());
      } else if (T.record()) {
        auto [It, Added] = Records.try_emplace(T.Name, &T);
        if (!Added) {
          if (It->second)
            Repeated.push_back(It->second);
          Repeated.push_back(&T);
          It->second = nullptr;
        }
      }
    }
    return llvm::Error::success();
  }
};

} // namespace

class BTFIntegerCallIndex final : private TableIndex {
  unsigned PointerBytes;
  FunctionNames Functions;
  llvm::DenseMap<llvm::StringRef, const Entry *> Records;
  llvm::BitVector UniqueFunctions;
  llvm::DenseMap<llvm::StringRef, const Entry *> RepeatedLayouts;

  const Entry *uniqueFunction(llvm::StringRef Name) const {
    const auto It = Functions.find_as(Name);
    if (It == Functions.end() || !UniqueFunctions[*It - Types.data()])
      return nullptr;
    return *It;
  }

  // The first embedded member can have the same address as its
  // enclosing record, even through an anonymous union. This only
  // prevents a conflict. It never proves a shared parameter type.
  bool startsWithRecord(const Entry *Outer, const Entry *Inner) const {
    for (unsigned Depth = 0; Depth < limits::types::kBTFMaxDepth; ++Depth) {
      if (!Outer->Count || Outer->word(8) || Outer->Value < Inner->Value)
        return false;
      const auto *First = unqualified(Outer->word(4));
      if (!First || !First->record() || First->Value > Outer->Value)
        return false;
      if (First == Inner)
        return true;
      Outer = First;
    }
    return false;
  }

  // Compare a bounded literal including its terminator. Index queries
  // must not consume the reader's mutable string budget.
  bool hasName(uint32_t Offset, llvm::StringRef Expected) const {
    if (Offset >= Input.Strings.size())
      return false;
    const auto Tail = Input.Strings.drop_front(Offset);
    return Tail.size() > Expected.size() && !Tail[Expected.size()] &&
           Tail.starts_with(Expected);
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
        if (Field && Field->Kind == BTF_KIND_PTR && !Member.empty() &&
            !hasName(Record->word(At), Member))
          return nullptr;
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

  std::optional<BTFScalarParameter> exactParameter(uint32_t ID) const {
    using Kind = BTFScalarParameter::Kind;
    const auto *T = unqualified(ID);
    const auto Type = scalar(T);
    if (!Type)
      return std::nullopt;
    if (Type->Pointer) {
      BTFScalarParameter P{Kind::Pointer, Type->Bytes};
      // Start below this pointer; do not cross another indirection or
      // confuse an incomplete declaration's type ID with an object size.
      Qualifiers Q;
      const auto *Object = unqualified(T->Value, &Q);
      if (Object && Object->Kind == BTF_KIND_STRUCT && Object->Count &&
          !Q.Const && !Q.Volatile)
        P.WritableStructBytes = Object->Value;
      if (Q.Volatile && Object) {
        if (Object->Kind == BTF_KIND_PTR)
          P.VolatilePointeeBytes = PointerBytes;
        else if (Object->record() || Object->enumeration() ||
                 Object->Kind == BTF_KIND_INT || Object->Kind == BTF_KIND_FLOAT)
          P.VolatilePointeeBytes = Object->Value;
      }
      return P;
    }
    // This path can supply a C declaration without an independent
    // member prototype. Do not erase char, bool, enum or bit-field
    // distinctions solely because their register width happens to fit.
    if (T->Kind != BTF_KIND_INT || (T->word(0) & (6u << 24)))
      return std::nullopt;
    return BTFScalarParameter{Type->Signed ? Kind::Signed : Kind::Unsigned,
                              Type->Bytes};
  }

  std::optional<BTFScalar> scalar(uint32_t ID) const {
    return scalar(unqualified(ID));
  }

  std::optional<BTFScalar> scalar(const Entry *T) const {
    if (!T)
      return std::nullopt;
    switch (T->Kind) {
    case BTF_KIND_PTR: {
      if (T->Count || T->Flag)
        return std::nullopt;
      const auto *Object = unqualified(T->Value);
      return BTFScalar{uint8_t(PointerBytes), false, true,
                       Object &&
                           (Object->record() || Object->Kind == BTF_KIND_FWD)};
    }
    case BTF_KIND_INT: {
      const auto Bits = T->word(0);
      if (T->Count || T->Flag || T->Value > PointerBytes ||
          (Bits & ~0x07000000u) != T->Value * 8)
        return std::nullopt;
      return BTFScalar{uint8_t(T->Value), T->signedInteger()};
    }
    case BTF_KIND_ENUM:
    case BTF_KIND_ENUM64:
      if (T->Value > PointerBytes)
        return std::nullopt;
      return BTFScalar{uint8_t(T->Value), T->Flag};
    default:
      return std::nullopt;
    }
  }

  bool sameScalarType(uint32_t A, uint32_t B) const {
    const auto X = scalar(A), Y = scalar(B);
    if (!X || !Y || X->Pointer != Y->Pointer)
      return false;
    if (!X->Pointer)
      return X->Bytes == Y->Bytes && X->Signed == Y->Signed;
    // A named local definition can belong to an inlined function in
    // another translation unit. Its parameter may have the same carrier
    // as the actual one, even when the records are entirely different.
    for (unsigned Depth = 0; Depth < limits::types::kBTFMaxDepth; ++Depth) {
      const auto *L = unqualified(A), *R = unqualified(B);
      if (!L || !R || L->Kind != R->Kind || L->Flag != R->Flag)
        return false;
      if (L->Kind == BTF_KIND_PTR) {
        if (L->Flag)
          return false;
        A = L->Value;
        B = R->Value;
        continue;
      }
      if (L == R)
        return true;
      // Separate copies of a named record can have different type IDs.
      // Do not equate anonymous types, arrays or callbacks by size.
      return !L->Name.empty() && L->Name == R->Name && L->Value == R->Value &&
             (L->record() || L->enumeration() ||
              (L->Kind == BTF_KIND_INT && L->word(0) == R->word(0)));
    }
    return false;
  }

  // Separate translation units can use different IDs for the same
  // top-level storage. Require the same fields, offsets and widths,
  // including bit-fields. This does not identify nested fields, give
  // a type to a callback or establish a receiver's identity.
  bool sameLayout(const Entry &A, const Entry &B) const {
    if (A.Kind != BTF_KIND_STRUCT || A.Kind != B.Kind || A.Value != B.Value ||
        A.Count != B.Count || A.Flag != B.Flag)
      return false;
    for (unsigned I = 0; I < A.Count; ++I) {
      const unsigned At = I * BTFMemberSize;
      if (A.word(At) != B.word(At) || A.word(At + 8) != B.word(At + 8))
        return false;
      const auto X = A.word(At + 4), Y = B.word(At + 4);
      if (X == Y)
        continue;
      const auto *L = unqualified(X), *R = unqualified(Y);
      if (!L || !R || L->Kind != R->Kind)
        return false;
      if (L == R)
        continue;
      if (L->record()) {
        if (!L->Count || L->Value != R->Value || L->Count != R->Count ||
            L->Flag != R->Flag || L->Name != R->Name)
          return false;
      } else if (!sameScalarType(X, Y))
        return false;
    }
    return true;
  }

public:
  BTFIntegerCallIndex(const Table &Input, unsigned PointerBytes)
      : TableIndex(Input), PointerBytes(PointerBytes) {}

  llvm::Error build() {
    llvm::SmallVector<const Entry *, 0> Repeated;
    if (auto E = indexCalls(Functions, Records, UniqueFunctions, Repeated))
      return E;
    for (const auto *R : Repeated) {
      auto [It, Added] = RepeatedLayouts.try_emplace(R->Name, R);
      if (!Added && It->second && !sameLayout(*It->second, *R))
        It->second = nullptr;
    }
    return llvm::Error::success();
  }

  void visit(BTFIntegerFunctionVisitor Visit) const {
    llvm::SmallVector<uint16_t, 8> Widths;
    bool Variadic;
    for (unsigned ID : UniqueFunctions.set_bits()) {
      const Entry &F = Types[ID];
      if (const auto *Proto = prototype(&F);
          Proto && signature(*Proto, Widths, Variadic))
        Visit(F.Name, Widths, Variadic);
    }
  }

  std::optional<llvm::SmallVector<BTFScalarParameter, 8>>
  voidParameters(llvm::StringRef Name, unsigned Limit) const {
    const auto *Proto = prototype(uniqueFunction(Name));
    if (!Proto || Proto->Flag || Proto->Value || Proto->Count > Limit)
      return std::nullopt;
    llvm::SmallVector<BTFScalarParameter, 8> Parameters;
    for (unsigned I = 0; I < Proto->Count; ++I) {
      const auto Parameter = exactParameter(Proto->word(I * BTFParamSize + 4));
      if (!Parameter)
        return std::nullopt;
      Parameters.push_back(*Parameter);
    }
    return Parameters;
  }

  std::optional<BTFMatchedSignature> methodDefinition(llvm::StringRef Function,
                                                      llvm::StringRef Name,
                                                      llvm::StringRef Member,
                                                      unsigned Limit) const {
    const Entry *Record = Records.lookup(Name);
    if (!Record || Record->Kind != BTF_KIND_STRUCT || Member.empty())
      return std::nullopt;
    std::optional<uint32_t> Offset;
    for (unsigned I = 0; I < Record->Count; ++I) {
      const unsigned At = I * BTFMemberSize;
      if (!hasName(Record->word(At), Member))
        continue;
      const uint32_t Bits = Record->word(At + 8);
      if (Offset || Bits % 8 || (Record->Flag && Bits >> 24))
        return std::nullopt;
      Offset = Bits / 8;
    }
    if (!Offset)
      return std::nullopt;
    const auto *Field = pointerMember(Record, *Offset, Member);
    if (!Field)
      return std::nullopt;
    return matchingDefinition(Function, unqualified(Field->Value), Limit);
  }

  std::optional<BTFMatchedSignature>
  pairedDefinition(llvm::StringRef Function, llvm::StringRef Peer,
                   unsigned Limit, llvm::StringRef OpaqueReceiver) const {
    if (Peer == Function)
      return std::nullopt;
    return matchingDefinition(Function, prototype(uniqueFunction(Peer)), Limit,
                              OpaqueReceiver);
  }

  bool wideRecordResult(llvm::StringRef Name) const {
    const auto *Proto = prototype(uniqueFunction(Name));
    if (!Proto || Proto->Flag)
      return false;
    const auto *T = unqualified(Proto->Value);
    if (!T || !T->record() || T->Value <= 2 * PointerBytes)
      return false;
    // A homogeneous FP/vector result can be wider than two GPRs but
    // still travel in registers. Require a real in-bounds integer or
    // pointer field, not just a size, tag, or alignment padding.
    for (unsigned I = 0; I < T->Count; ++I) {
      const unsigned At = I * BTFMemberSize;
      const uint32_t Bits = T->word(At + 8);
      if ((T->Flag && (Bits >> 24)) || Bits % 8)
        continue;
      if (const auto P = exactParameter(T->word(At + 4));
          P && P->Bytes && uint64_t(Bits / 8) + P->Bytes <= T->Value)
        return true;
    }
    return false;
  }

  std::optional<BTFUnaryScalar> unaryScalar(llvm::StringRef Name) const {
    const auto *Proto = prototype(uniqueFunction(Name));
    if (!Proto || Proto->Flag || Proto->Count != 1)
      return std::nullopt;
    const auto Argument = exactParameter(Proto->word(4));
    const auto Result = exactParameter(Proto->Value);
    if (!Argument || !Result)
      return std::nullopt;
    return BTFUnaryScalar{*Argument, *Result};
  }

  std::optional<BTFIntegerCallback>
  receiverDefinition(llvm::StringRef Function, llvm::StringRef Name,
                     unsigned RegisterCount) const {
    const auto *Proto = prototype(uniqueFunction(Function));
    if (!Proto || !Proto->Count || Proto->Count > RegisterCount)
      return std::nullopt;
    const auto *First = unqualified(Proto->word(4));
    if (!First || First->Kind != BTF_KIND_PTR)
      return std::nullopt;
    const auto *Record = unqualified(First->Value);
    if (!Record || Record->Kind != BTF_KIND_STRUCT ||
        (!Name.empty() && Record->Name != Name))
      return std::nullopt;
    return callbackSignature(Proto, RegisterCount, /*Member=*/false);
  }

  bool matchesRecordPointers(llvm::StringRef Function, llvm::StringRef Result,
                             llvm::ArrayRef<llvm::StringRef> Parameters) const {
    const auto *Proto = prototype(uniqueFunction(Function));
    if (!Proto || Proto->Count != Parameters.size())
      return false;
    const auto Matches = [&](uint32_t ID, llvm::StringRef Name) {
      const auto *T = unqualified(ID);
      if (!T)
        return false;
      if (Name.empty())
        return T->Kind == BTF_KIND_INT || T->enumeration();
      if (T->Kind != BTF_KIND_PTR)
        return false;
      const auto *Record = unqualified(T->Value);
      return Record && Record->Kind == BTF_KIND_STRUCT && Record->Name == Name;
    };
    if (!Matches(Proto->Value, Result))
      return false;
    for (auto [I, Name] : llvm::enumerate(Parameters))
      if (!Matches(Proto->word(I * BTFParamSize + 4), Name))
        return false;
    return true;
  }

  bool hasRecordReceiver(llvm::StringRef Function,
                         unsigned RegisterCount) const {
    return receiverDefinition(Function, {}, RegisterCount).has_value();
  }

  bool parameterMemberAt(uint32_t ID, unsigned I, uint32_t Offset,
                         unsigned Bytes) const {
    if (!Offset || !Bytes || Bytes > PointerBytes ||
        ID >= UniqueFunctions.size() || !UniqueFunctions[ID])
      return false;
    const auto *P = prototype(&Types[ID]);
    if (!P || P->Flag || I >= P->Count)
      return false;
    const auto *Arg = unqualified(P->word(I * BTFParamSize + 4));
    if (!Arg || Arg->Kind != BTF_KIND_PTR || Arg->Flag || Arg->Count)
      return false;
    const auto *R = unqualified(Arg->Value);
    if (!R || R->Kind != BTF_KIND_STRUCT || R->Name.empty() ||
        (!Records.lookup(R->Name) && !RepeatedLayouts.lookup(R->Name)) ||
        uint64_t(Offset) + Bytes > R->Value)
      return false;
    // A machine displacement can span by-value structs. At each level,
    // exactly one field must contain the entire access. Never choose a
    // union arm or carry an offset through a pointer.
    for (unsigned Depth = 0; Depth < limits::types::kBTFMaxDepth; ++Depth) {
      const uint64_t Start = uint64_t(Offset) * 8;
      const Entry *T = nullptr;
      uint32_t Base = 0;
      for (unsigned J = 0; J < R->Count; ++J) {
        const auto At = J * BTFMemberSize;
        const uint32_t Raw = R->word(At + 8);
        const uint32_t Bits = R->Flag ? Raw & 0xffffff : Raw;
        if (Bits >= Start + Bytes * 8)
          continue;
        if (R->Flag && (Raw >> 24)) {
          if (Bits + (Raw >> 24) > Start)
            return false;
          continue;
        }
        const auto Field = R->word(At + 4);
        if (Bits < Start && fits(Field, (Start - Bits) / 8, PointerBytes))
          continue;
        if (T || Bits > Start || Bits % 8)
          return false;
        T = unqualified(Field);
        if (!T)
          return false;
        Base = Bits / 8;
        if (T->record()) {
          if (!T->Count || T->Value > R->Value - Base ||
              uint64_t(Offset - Base) + Bytes > T->Value)
            return false;
        } else {
          const auto Type = scalar(Field);
          if (Bits != Start || !Type || Type->Bytes != Bytes || !R->word(At))
            return false;
        }
      }
      if (!T)
        return false;
      if (!T->record() || (Offset == Base && T->Value == Bytes))
        return true;
      // Repeated outer tags agree on field extents only. Their inner
      // members can differ even when the two structs have the same size.
      if (T->Kind != BTF_KIND_STRUCT ||
          (!R->Name.empty() && Records.lookup(R->Name) != R))
        return false;
      Offset -= Base;
      R = T;
    }
    return false;
  }

  BTFRecordArguments sharedRecordArguments(llvm::StringRef A,
                                           llvm::StringRef B) const {
    BTFRecordArguments Result;
    const auto *X = prototype(uniqueFunction(A));
    const auto *Y = prototype(uniqueFunction(B));
    if (!X || !Y || X->Flag || Y->Flag || !Y->Count || X->Count > 8 ||
        Y->Count > 8)
      return Result;
    const auto Record = [&](const Entry *P, unsigned I) -> const Entry * {
      const auto *Arg = unqualified(P->word(I * BTFParamSize + 4));
      return Arg && Arg->Kind == BTF_KIND_PTR ? unqualified(Arg->Value)
                                              : nullptr;
    };
    for (unsigned I = 0; I < X->Count; ++I) {
      const auto *R = Record(X, I);
      if (!R || R->Kind != BTF_KIND_STRUCT || !R->Value || R->Name.empty() ||
          Records.lookup(R->Name) != R)
        continue;
      if (I < Y->Count) {
        const auto *Other = Record(Y, I);
        if (Other && Other->Kind == BTF_KIND_STRUCT && Other->Value &&
            !Other->Name.empty() && Other->Name != R->Name &&
            Records.lookup(Other->Name) == Other &&
            !startsWithRecord(R, Other) && !startsWithRecord(Other, R))
          Result.Different |= 1u << I;
      }
      // Both declarations refer to this table's string pool. Keep
      // different offsets distinct even if their contents happen to match.
      const auto Name = X->word(I * BTFParamSize);
      for (unsigned J = 0; J < Y->Count; ++J) {
        if (I != J && (!Name || Name >= Input.Strings.size() ||
                       Name != Y->word(J * BTFParamSize)))
          continue;
        if (Record(Y, J) != R)
          continue;
        Result.Destinations[I] |= 1u << J;
        (I == J ? Result.Same : Result.Moved) |= 1u << I;
      }
    }
    return Result;
  }

  bool hasFunction(llvm::StringRef Name) const {
    return Functions.find_as(Name) != Functions.end();
  }

  size_t typeCount() const { return Types.size(); }

  llvm::StringRef definitionName(llvm::StringRef Name, uint32_t *ID) const {
    const auto *F = uniqueFunction(Name);
    const bool Defined = prototype(F) != nullptr;
    if (ID)
      *ID = Defined ? static_cast<uint32_t>(F - Types.data()) : 0;
    return Defined ? F->Name : llvm::StringRef();
  }

  bool emptyStruct(llvm::StringRef Tag) const {
    const auto *R = Records.lookup(Tag);
    return R && R->Kind == BTF_KIND_STRUCT && !R->Flag && !R->Value &&
           !R->Count;
  }

  bool pointsTo(llvm::StringRef Function, unsigned Position,
                BTFPointerTarget Kind, llvm::StringRef Name) const {
    const auto *P = prototype(uniqueFunction(Function));
    if (!P || P->Flag || Position >= P->Count)
      return false;
    const auto *A = unqualified(P->word(Position * BTFParamSize + 4));
    if (!A || A->Flag || A->Kind != BTF_KIND_PTR)
      return false;
    const auto *T = unqualified(A->Value);
    if (!T || T->Name != Name)
      return false;
    switch (Kind) {
    case BTFPointerTarget::Struct:
      return T->Kind == BTF_KIND_STRUCT && Records.lookup(Name) == T;
    case BTFPointerTarget::Integer:
      return T->Kind == BTF_KIND_INT && !T->Flag && !T->Count;
    case BTFPointerTarget::Function:
      return T->Kind == BTF_KIND_FUNC_PROTO && !T->Flag;
    }
    return false;
  }

  bool selfPointerPair(llvm::StringRef Tag, llvm::StringRef First,
                       llvm::StringRef Second) const {
    const auto *R = Records.lookup(Tag);
    if (!R || Tag.empty() || First.empty() || Second.empty() ||
        First == Second || R->Kind != BTF_KIND_STRUCT || R->Flag ||
        R->Count != 2 || R->Value != 2 * PointerBytes)
      return false;
    for (unsigned I = 0; I < 2; ++I) {
      const auto At = I * BTFMemberSize;
      const auto Off = R->word(At);
      const auto *Field = unqualified(R->word(At + 4));
      if (!Off || !hasName(Off, I ? Second : First) ||
          R->word(At + 8) != I * PointerBytes * 8 || !Field ||
          Field->Kind != BTF_KIND_PTR || Field->Flag || Field->Count ||
          unqualified(Field->Value) != R)
        return false;
    }
    return true;
  }

  bool returnsNamedEnum(llvm::StringRef Name, llvm::StringRef Tag) const {
    const auto *P = prototype(uniqueFunction(Name));
    const auto *Result = P && !P->Flag ? unqualified(P->Value) : nullptr;
    return Result && Result->enumeration() && !Tag.empty() &&
           Result->Name == Tag;
  }

  bool samePointerPositions(llvm::StringRef Name, unsigned A,
                            unsigned B) const {
    const auto *P = prototype(uniqueFunction(Name));
    if (!P || P->Flag || A > P->Count || B > P->Count)
      return false;
    auto Type = [&](unsigned I) {
      return I ? P->word((I - 1) * BTFParamSize + 4) : P->Value;
    };
    const auto X = Type(A), Y = Type(B);
    const auto *T = unqualified(X);
    return T && T->Kind == BTF_KIND_PTR && sameScalarType(X, Y);
  }

  bool sameScalarTypes(uint32_t A, uint32_t B) const {
    if (A >= UniqueFunctions.size() || B >= UniqueFunctions.size() ||
        !UniqueFunctions[A] || !UniqueFunctions[B])
      return false;
    const auto *X = prototype(&Types[A]);
    const auto *Y = prototype(&Types[B]);
    if (!X || !Y || X->Flag || Y->Flag || X->Count != Y->Count ||
        ((X->Value || Y->Value) && !sameScalarType(X->Value, Y->Value)))
      return false;
    for (unsigned I = 0; I != X->Count; ++I) {
      const auto Offset = I * BTFParamSize + 4;
      if (!sameScalarType(X->word(Offset), Y->word(Offset)))
        return false;
    }
    return true;
  }

  std::optional<BTFScalarDefinition>
  scalarDefinition(llvm::StringRef Name, unsigned RegisterCount,
                   bool RequireStatic) const {
    return scalarDefinition(uniqueFunction(Name), RegisterCount, RequireStatic);
  }

  bool adjacentDefinitions(uint32_t Left, uint32_t Right) const {
    if (Left >= Right || Right >= UniqueFunctions.size() ||
        !UniqueFunctions[Left] || !UniqueFunctions[Right] ||
        !prototype(&Types[Left]) || !prototype(&Types[Right]))
      return false;
    // A FUNC value is the ID of its validated FUNC_PROTO. A shared
    // prototype can precede both, leaving the FUNC records adjacent.
    return Right - Left == 1 ||
           (Right - Left == 2 && Types[Right].Value == Right - 1);
  }

  std::optional<BTFScalarDefinition>
  scalarDefinitionByID(uint32_t ID, unsigned RegisterCount,
                       bool RequireStatic) const {
    if (ID >= UniqueFunctions.size() || !UniqueFunctions[ID])
      return std::nullopt;
    return scalarDefinition(&Types[ID], RegisterCount, RequireStatic);
  }

  std::optional<BTFScalarDefinition>
  scalarDefinition(const Entry *F, unsigned RegisterCount,
                   bool RequireStatic) const {
    const auto *P = prototype(F);
    // A definition can have an empty parameter list. An ellipsis is a
    // separate trailing record with type ID zero, rejected below.
    if (!P || P->Flag || P->Count > RegisterCount ||
        (RequireStatic && F->Count != FUNC_STATIC))
      return std::nullopt;
    if (!P->Value)
      return withParameters(P, {});
    const auto Result = scalar(P->Value);
    if (!Result)
      return std::nullopt;
    return withParameters(P, *Result);
  }

  std::optional<BTFScalarDefinition>
  unsignedWordResultByID(uint32_t ID, unsigned RegisterCount) const {
    if (PointerBytes != 8 || ID >= UniqueFunctions.size() ||
        !UniqueFunctions[ID])
      return std::nullopt;
    const auto *P = prototype(&Types[ID]);
    if (!P || P->Flag || P->Count > RegisterCount || !P->Value)
      return std::nullopt;
    const auto *R = unqualified(P->Value);
    if (!R || R->Kind != BTF_KIND_STRUCT || R->Count != 1 || R->Flag ||
        R->Value != 8 || R->Name.empty() || Records.lookup(R->Name) != R ||
        R->word(8) || !R->word(0) || R->word(0) >= Input.Strings.size() ||
        !Input.Strings[R->word(0)])
      return std::nullopt;
    const auto *Field = unqualified(R->word(4));
    if (!Field || Field->Kind != BTF_KIND_INT || Field->Flag || Field->Count ||
        Field->Value != 8 || Field->word(0) != 64)
      return std::nullopt;
    return withParameters(P, {8, false});
  }

  std::optional<BTFScalarDefinition> withParameters(const Entry *P,
                                                    BTFScalar Result) const {
    BTFScalarDefinition D;
    D.Result = Result;
    D.Parameters.reserve(P->Count);
    for (unsigned I = 0; I != P->Count; ++I) {
      const auto At = I * BTFParamSize;
      const auto Off = P->word(At);
      auto Type = scalar(P->word(At + 4));
      if (!Type || !Off || Off >= Input.Strings.size())
        return std::nullopt;
      const auto Tail = Input.Strings.drop_front(Off).take_front(
          limits::types::kBTFMaxParameterNameBytes + 1);
      // Find the terminator and validate the ASCII spelling in one pass.
      // Stopping on an invalid byte or at the length limit rejects the name.
      static constexpr auto Identifier = [] {
        std::array<bool, 256> Allowed{};
        for (unsigned C = 0; C < Allowed.size(); ++C)
          Allowed[C] = (C >= '0' && C <= '9') || (C >= 'A' && C <= 'Z') ||
                       (C >= 'a' && C <= 'z') || C == '_';
        return Allowed;
      }();
      if (llvm::isDigit(Tail.front()))
        return std::nullopt;
      size_t Len = 0;
      while (Len < Tail.size() &&
             Identifier[static_cast<unsigned char>(Tail[Len])])
        ++Len;
      if (!Len || Len == Tail.size() || Tail[Len])
        return std::nullopt;
      const auto Param = Tail.take_front(Len);
      if (llvm::any_of(D.Parameters,
                       [&](const auto &Arg) { return Arg.Name == Param; }))
        return std::nullopt;
      D.Parameters.push_back({*Type, Param.str()});
    }
    return D;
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
    const auto *Arg = parameter(prototype(uniqueFunction(Caller)), Parameter,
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
    const Entry *Owner = prototype(uniqueFunction(Caller));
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
    const auto *Proto = prototype(uniqueFunction(Name));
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
  // A duplicated record in another translation unit cannot establish
  // member types here. Only accept a plain, unqualified pointer to a
  // complete named struct at this API's known receiver position.
  bool sameOpaqueReceiver(uint32_t A, uint32_t B, llvm::StringRef Tag) const {
    if (Tag.empty())
      return false;
    const auto Receiver = [&](uint32_t ID) -> const Entry * {
      const auto &P = Types[ID];
      if (P.Kind != BTF_KIND_PTR || P.Flag || P.Count)
        return nullptr;
      const auto &R = Types[P.Value];
      if (R.Kind != BTF_KIND_STRUCT || !R.Count || !R.Value || R.Name != Tag)
        return nullptr;
      return &R;
    };
    const auto *L = Receiver(A);
    const auto *R = Receiver(B);
    return L && R && (L == R || RepeatedLayouts.lookup(Tag));
  }

  std::optional<BTFMatchedSignature>
  matchingDefinition(llvm::StringRef Function, const Entry *Other,
                     unsigned Limit,
                     llvm::StringRef OpaqueReceiver = {}) const {
    const auto *P = prototype(uniqueFunction(Function));
    if (!P || !Other || Other->Kind != BTF_KIND_FUNC_PROTO || Other->Flag ||
        P->Value != Other->Value || P->Count != Other->Count ||
        !callbackSignature(P, Limit, /*Member=*/false))
      return std::nullopt;
    // Parameter names need not match. Compare the actual types before
    // lowering to scalar carriers, including the enum's signedness.
    const auto Carrier = [&](uint32_t ID) -> std::optional<BTFScalarParameter> {
      if (const auto *T = unqualified(ID); T && T->enumeration()) {
        using Kind = BTFScalarParameter::Kind;
        return BTFScalarParameter{T->Flag ? Kind::Signed : Kind::Unsigned,
                                  uint16_t(T->Value)};
      }
      return exactParameter(ID);
    };
    BTFMatchedSignature Out;
    if (P->Value) {
      Out.Result = Carrier(P->Value);
      if (!Out.Result)
        return std::nullopt;
    }
    for (unsigned I = 0; I < P->Count; ++I) {
      const unsigned At = I * BTFParamSize + 4;
      const auto A = P->word(At), B = Other->word(At);
      if (A != B && (I || !sameOpaqueReceiver(A, B, OpaqueReceiver)))
        return std::nullopt;
      auto Arg = Carrier(A);
      if (!Arg)
        return std::nullopt;
      if (A != B)
        Arg->WritableStructBytes = 0;
      Out.Parameters.push_back(*Arg);
    }
    return Out;
  }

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
// A distilled base is a dictionary of named kernel types. Its IDs and
// string offsets precede the module's own ranges. Resolve the dictionary
// once, then translate only reference fields in a private type stream.
// The ordinary split reader validates the combined graph before publishing.
class DistilledIndex : private TableIndex {
  size_t FirstLocal = 0;
  std::vector<uint32_t> IDs;
  llvm::DenseMap<uint32_t, uint32_t> Strings;

  static uint32_t nameOffset(const Entry &T) {
    return readLE<uint32_t>(T.Payload - CommonTypeSize);
  }

  // Only a record stored by value fixes the kernel record's size. A pointer
  // breaks the chain, including through qualified typedefs and arrays.
  bool markEmbedded(uint32_t ID, llvm::BitVector &Embedded) const {
    for (unsigned D = 0; D < limits::types::kBTFMaxDepth; ++D) {
      if (ID < FirstLocal) {
        Embedded.set(ID);
        return true;
      }
      const auto &T = Types[ID];
      switch (T.Kind) {
      case BTF_KIND_TYPEDEF:
      case BTF_KIND_TYPE_TAG:
      case BTF_KIND_CONST:
      case BTF_KIND_VOLATILE:
      case BTF_KIND_RESTRICT:
        ID = T.Value;
        break;
      case BTF_KIND_ARRAY:
        ID = T.word(0);
        break;
      default:
        return true;
      }
    }
    return false;
  }

  // A name can belong to several C namespaces and several translation
  // units. Keep ambiguous matches distinct from missing ones. In particular,
  // never choose the first of two definitions with the same name and size.
  struct Match {
    uint32_t ID = 0;
    bool Ambiguous = false;
    void add(uint32_t Value) {
      Ambiguous = ID != 0;
      ID = Value;
    }
  };

  using Key = std::tuple<llvm::StringRef, unsigned, uint32_t, uint32_t>;
  static Key exact(const Entry &T) {
    if (T.Kind == BTF_KIND_FWD)
      return {T.Name, T.Kind, 0, T.Flag};
    // Distillation stores both enumeration kinds as sized ENUMs.
    unsigned Kind = T.enumeration() ? unsigned(BTF_KIND_ENUM) : T.Kind;
    return {T.Name, Kind, T.Value, T.Kind == BTF_KIND_INT ? T.word(0) : 0};
  }
  static Key unsized(const Entry &T) { return {T.Name, T.Kind, 0, 1}; }

  llvm::Error match(llvm::ArrayRef<Entry> Kernel,
                    const llvm::BitVector &Embedded) {
    llvm::DenseMap<Key, Match> Wanted;
    for (uint32_t I = 1; I < FirstLocal; ++I) {
      const auto &T = Types[I];
      Wanted.try_emplace(exact(T));
      if (T.record() && !Embedded[I])
        Wanted.try_emplace(unsized(T));
    }
    auto Add = [&](Key K, uint32_t I) {
      auto It = Wanted.find(K);
      if (It != Wanted.end())
        It->second.add(I);
    };
    for (uint32_t I = 1; I < Kernel.size(); ++I) {
      const auto &T = Kernel[I];
      if (T.Name.empty())
        continue;
      Add(exact(T), I);
      if (T.record()) {
        Add(unsized(T), I);
        Add({T.Name, BTF_KIND_FWD, 0, T.Kind == BTF_KIND_UNION}, I);
      }
    }

    IDs.resize(Types.size());
    for (uint32_t I = 1; I < FirstLocal; ++I) {
      const auto &T = Types[I];
      Match M = Wanted.lookup(exact(T));
      if (T.record() && !Embedded[I]) {
        auto Any = Wanted.lookup(unsized(T));
        if (!Any.Ambiguous)
          M = Any;
      }
      if (!M.ID || M.Ambiguous)
        return llvm::createStringError(
            "distilled type relocation: %s kernel type %u (%s)",
            M.Ambiguous ? "ambiguous" : "missing", I, T.Name.str().c_str());
      IDs[I] = M.ID;
      Strings.try_emplace(nameOffset(T), nameOffset(Kernel[M.ID]));
    }
    for (uint32_t I = FirstLocal; I < Types.size(); ++I)
      IDs[I] = Kernel.size() + (I - FirstLocal);
    return llvm::Error::success();
  }

  bool rewrite(const Entry &T, uint8_t *Header, size_t KernelStrings) const {
    auto Name = [&](uint8_t *At) {
      uint32_t Offset = readLE<uint32_t>(At);
      if (!Offset)
        return true;
      if (Offset < Input.Strings.size()) {
        Offset = Strings.lookup(Offset);
        if (!Offset)
          return false;
      } else {
        uint64_t Local = Offset - Input.Strings.size();
        if (Local >= LocalStrings)
          return false;
        Offset = KernelStrings + Local;
      }
      llvm::support::endian::write32le(At, Offset);
      return true;
    };
    auto Type = [&](uint8_t *At) {
      llvm::support::endian::write32le(At, IDs[readLE<uint32_t>(At)]);
    };
    if (!Name(Header))
      return false;
    uint8_t *P = Header + CommonTypeSize;
    switch (T.Kind) {
    case BTF_KIND_ARRAY:
      Type(P);
      Type(P + 4);
      break;
    case BTF_KIND_STRUCT:
    case BTF_KIND_UNION:
    case BTF_KIND_FUNC_PROTO: {
      if (T.Kind == BTF_KIND_FUNC_PROTO)
        Type(Header + 8);
      const auto Step = T.record() ? BTFMemberSize : BTFParamSize;
      for (unsigned I = 0; I < T.Count; ++I, P += Step) {
        if (!Name(P))
          return false;
        Type(P + 4);
      }
      break;
    }
    case BTF_KIND_ENUM:
    case BTF_KIND_ENUM64:
      for (unsigned I = 0; I < T.Count; ++I) {
        if (!Name(P))
          return false;
        P += T.Kind == BTF_KIND_ENUM ? BTFEnumSize : BTFEnum64Size;
      }
      break;
    case BTF_KIND_DATASEC:
      for (unsigned I = 0; I < T.Count; ++I, P += BTFDataSecVarSize)
        Type(P);
      break;
    case BTF_KIND_INT:
    case BTF_KIND_FLOAT:
    case BTF_KIND_FWD:
      break;
    default:
      Type(Header + 8);
      break;
    }
    return true;
  }

  size_t LocalStrings = 0;

public:
  explicit DistilledIndex(const Table &Input) : TableIndex(Input) {}

  llvm::Expected<std::vector<uint8_t>>
  relocate(Table Split, llvm::ArrayRef<Entry> Kernel, size_t KernelStrings) {
    size_t Fields = 0;
    if (!index(Input.Types, Fields))
      return llvm::createStringError("invalid distilled base type stream");
    FirstLocal = Types.size();
    for (uint32_t I = 1; I < FirstLocal; ++I) {
      const Entry &T = Types[I];
      if (T.Name.empty() || T.Count ||
          !(T.record() || T.Kind == BTF_KIND_INT || T.Kind == BTF_KIND_ENUM ||
            T.Kind == BTF_KIND_FLOAT || T.Kind == BTF_KIND_FWD) ||
          !valid(T, FirstLocal))
        return llvm::createStringError(
            "distilled type relocation requires named base descriptors");
    }
    LocalStrings = Split.Strings.size();
    if (LocalStrings > UINT32_MAX - Input.Strings.size() ||
        LocalStrings > UINT32_MAX - KernelStrings ||
        !index(Split.Types, Fields, Split.Strings) ||
        Kernel.size() + (Types.size() - FirstLocal) >
            limits::types::kBTFMaxTypes + 1)
      return llvm::createStringError("invalid distilled split BTF table");

    // Validate the original reference space before following any chain.
    for (uint32_t I = FirstLocal; I < Types.size(); ++I)
      if (!valid(Types[I], Types.size()))
        return llvm::createStringError("invalid split reference at type %u", I);
    llvm::BitVector Embedded(FirstLocal);
    for (uint32_t I = FirstLocal; I < Types.size(); ++I) {
      const Entry &T = Types[I];
      if (T.record())
        for (unsigned J = 0; J < T.Count; ++J)
          if (!markEmbedded(T.word(J * BTFMemberSize + 4), Embedded))
            return llvm::createStringError("invalid embedded BTF type chain");
    }
    if (auto E = match(Kernel, Embedded))
      return std::move(E);
    std::vector<uint8_t> Copy(Split.Types.begin(), Split.Types.end());
    for (uint32_t I = FirstLocal; I < Types.size(); ++I) {
      const Entry &T = Types[I];
      size_t At = T.Payload - Split.Types.data() - CommonTypeSize;
      if (!rewrite(T, Copy.data() + At, KernelStrings))
        return llvm::createStringError(
            "invalid distilled BTF string reference");
    }
    return Copy;
  }
};

class Reader : private TableIndex {
  TypeLibrary &Library;
  BTFTypeImportStats Stats;
  size_t BaseEnd = 0;
  llvm::StringRef ModuleStrings;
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

  TypeExprRef memberRecord(const Entry &T, unsigned Depth,
                           llvm::StringRef Extension) {
    auto R = std::make_shared<RecordDef>();
    R->Union = T.Kind == BTF_KIND_UNION;
    R->Size = T.Value;
    R->Members.reserve(T.Count);
    for (unsigned I = 0; I < T.Count; ++I) {
      const unsigned At = I * BTFMemberSize;
      const uint32_t ID = T.word(At + 4), Bits = T.word(At + 8);
      Member &M = R->Members.emplace_back();
      M.Name = name(T.word(At), Extension).str();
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

  TypeExprRef enumeration(const Entry &T, llvm::StringRef Extension) {
    auto E = std::make_shared<EnumDef>();
    const bool Wide = T.Kind == BTF_KIND_ENUM64;
    E->Underlying = *integer(T.Value, T.Flag);
    E->Values.reserve(T.Count);
    for (unsigned I = 0; I < T.Count; ++I) {
      unsigned At = I * (Wide ? BTFEnum64Size : BTFEnumSize);
      uint64_t Value = T.word(At + 4);
      if (Wide)
        Value |= uint64_t(T.word(At + 8)) << 32;
      E->Values.push_back({name(T.word(At), Extension).str(), Value, {}});
    }
    return makeEnum(std::move(E));
  }

  TypeExprRef build(uint32_t TypeID, unsigned Depth) {
    const Entry &T = Types[TypeID];
    const auto Extension = TypeID < BaseEnd ? llvm::StringRef{} : ModuleStrings;
    switch (T.Kind) {
    case BTF_KIND_INT: {
      if ((T.word(0) & (4u << 24)) && T.Value == 1)
        return makeBuiltin(Builtin::Bool);
      const bool Signed = T.signedInteger();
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
      return memberRecord(T, Depth, Extension);
    case BTF_KIND_ENUM:
    case BTF_KIND_ENUM64:
      if (T.forwardEnum()) {
        // Do not let a complete definition with the same spelling give
        // this declaration a width, even if that definition occurs later.
        std::string Tag = T.Name.str();
        if (Names.contains(Tag) || Library.find(Tag)) {
          Tag += "__btf_" + std::to_string(TypeID);
          if (Names.contains(Tag) || Library.find(Tag))
            return {};
        }
        return makeNamed(std::move(Tag), TypeKind::Enum);
      }
      return enumeration(T, Extension);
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
            {name(T.word(I * BTFParamSize), Extension).str(), std::move(P)});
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
    Cache[ID] = build(ID, Depth);
    Active[ID] = false;
    return Cache[ID];
  }

public:
  Reader(const Table &Input, TypeLibrary &Library)
      : TableIndex(Input), Library(Library) {}

  llvm::Expected<BTFTypeImportStats> run(std::optional<Table> Module = {},
                                         bool StandaloneModule = false,
                                         std::optional<Table> Distilled = {}) {
    size_t Fields = 0;
    if (!index(Input.Types, Fields))
      return llvm::createStringError("invalid or oversized BTF type stream");
    BaseEnd = Types.size();
    std::vector<uint8_t> Relocated;
    if (Module) {
      if (Distilled) {
        auto Stream = DistilledIndex(*Distilled)
                          .relocate(*Module, Types, Input.Strings.size());
        if (!Stream)
          return Stream.takeError();
        Relocated = std::move(*Stream);
        Module->Types = Relocated;
      }
      ModuleStrings = Module->Strings;
      if (ModuleStrings.size() > UINT32_MAX - Input.Strings.size() ||
          !index(Module->Types, Fields, ModuleStrings))
        return llvm::createStringError(
            "invalid or oversized split BTF type stream");
    }
    Cache.resize(Types.size());
    Active.resize(Types.size());
    Cache[0] = makeBuiltin(Builtin::Void);
    for (uint32_t I = 1; I < Types.size(); ++I) {
      const Entry &T = Types[I];
      // A base reference must be valid even without the module. Appending
      // a module must never make a dangling kernel reference resolve.
      if (!valid(T, I < BaseEnd ? BaseEnd : Types.size(), StandaloneModule))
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
      if (T.enumeration() && T.Value && !T.Name.empty())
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
      auto Body = build(IDs[I], 0);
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

static llvm::Expected<std::shared_ptr<const BTFIntegerCallIndex>>
buildCallIndex(const Table &Input, unsigned PointerBytes) {
  if (PointerBytes != 4 && PointerBytes != 8)
    return llvm::createStringError("invalid .BTF header or pointer width");
  auto Index = std::make_shared<BTFIntegerCallIndex>(Input, PointerBytes);
  if (auto Error = Index->build())
    return Error;
  return Index;
}

llvm::Expected<std::shared_ptr<const BTFIntegerCallIndex>>
indexBTFIntegerCalls(Bytes Data, unsigned PointerBytes) {
  const auto Input = tableAt(Data);
  if (!Input)
    return llvm::createStringError("invalid .BTF header or pointer width");
  return buildCallIndex(*Input, PointerBytes);
}

std::optional<llvm::SmallVector<BTFScalarParameter, 8>>
btfVoidParameters(const BTFIntegerCallIndex &Index, llvm::StringRef Function,
                  unsigned Limit) {
  return Index.voidParameters(Function, Limit);
}

std::optional<BTFMatchedSignature>
btfMethodDefinition(const BTFIntegerCallIndex &Index, llvm::StringRef Function,
                    llvm::StringRef Record, llvm::StringRef Member,
                    unsigned Limit) {
  return Index.methodDefinition(Function, Record, Member, Limit);
}

std::optional<BTFMatchedSignature>
btfPairedDefinition(const BTFIntegerCallIndex &Index, llvm::StringRef Function,
                    llvm::StringRef Peer, unsigned Limit,
                    llvm::StringRef OpaqueReceiver) {
  return Index.pairedDefinition(Function, Peer, Limit, OpaqueReceiver);
}

bool btfWideRecordResult(const BTFIntegerCallIndex &Index,
                         llvm::StringRef Function) {
  return Index.wideRecordResult(Function);
}

std::optional<BTFUnaryScalar>
btfUnaryScalarDefinition(const BTFIntegerCallIndex &Index,
                         llvm::StringRef Function) {
  return Index.unaryScalar(Function);
}

bool btfHasFunction(const BTFIntegerCallIndex &Index, llvm::StringRef Name) {
  return Index.hasFunction(Name);
}

size_t btfTypeCount(const BTFIntegerCallIndex &Index) {
  return Index.typeCount();
}

llvm::StringRef btfDefinitionName(const BTFIntegerCallIndex &Index,
                                  llvm::StringRef Name, uint32_t *ID) {
  return Index.definitionName(Name, ID);
}

bool btfAdjacentDefinitions(const BTFIntegerCallIndex &Index, uint32_t Left,
                            uint32_t Right) {
  return Index.adjacentDefinitions(Left, Right);
}

std::optional<BTFScalarDefinition>
btfScalarDefinition(const BTFIntegerCallIndex &Index, llvm::StringRef Name,
                    unsigned RegisterCount, bool RequireStatic) {
  return Index.scalarDefinition(Name, RegisterCount, RequireStatic);
}

std::optional<BTFScalarDefinition>
btfScalarDefinitionByID(const BTFIntegerCallIndex &Index, uint32_t ID,
                        unsigned RegisterCount, bool RequireStatic) {
  return Index.scalarDefinitionByID(ID, RegisterCount, RequireStatic);
}

std::optional<BTFScalarDefinition>
btfUnsignedWordResultByID(const BTFIntegerCallIndex &Index, uint32_t ID,
                          unsigned RegisterCount) {
  return Index.unsignedWordResultByID(ID, RegisterCount);
}

bool btfEmptyStruct(const BTFIntegerCallIndex &Index, llvm::StringRef Tag) {
  return Index.emptyStruct(Tag);
}

bool btfPointsTo(const BTFIntegerCallIndex &Index, llvm::StringRef Function,
                 unsigned Position, BTFPointerTarget Kind,
                 llvm::StringRef Name) {
  return Index.pointsTo(Function, Position, Kind, Name);
}

bool btfSelfPointerPair(const BTFIntegerCallIndex &Index, llvm::StringRef Tag,
                        llvm::StringRef First, llvm::StringRef Second) {
  return Index.selfPointerPair(Tag, First, Second);
}

bool btfReturnsNamedEnum(const BTFIntegerCallIndex &Index, llvm::StringRef Name,
                         llvm::StringRef Tag) {
  return Index.returnsNamedEnum(Name, Tag);
}

bool btfSamePointerPositions(const BTFIntegerCallIndex &Index,
                             llvm::StringRef Name, unsigned A, unsigned B) {
  return Index.samePointerPositions(Name, A, B);
}

bool btfSameScalarTypes(const BTFIntegerCallIndex &Index, uint32_t A,
                        uint32_t B) {
  return Index.sameScalarTypes(A, B);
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

bool btfParameterMemberAt(const BTFIntegerCallIndex &Index, uint32_t ID,
                          unsigned I, uint32_t Offset, unsigned Bytes) {
  return Index.parameterMemberAt(ID, I, Offset, Bytes);
}

BTFRecordArguments btfSharedRecordArguments(const BTFIntegerCallIndex &Index,
                                            llvm::StringRef A,
                                            llvm::StringRef B) {
  return Index.sharedRecordArguments(A, B);
}

std::optional<BTFIntegerCallback>
btfReceiverDefinition(const BTFIntegerCallIndex &Index,
                      llvm::StringRef Function, llvm::StringRef Record,
                      unsigned RegisterCount) {
  return Index.receiverDefinition(Function, Record, RegisterCount);
}

bool btfMatchesRecordPointers(const BTFIntegerCallIndex &Index,
                              llvm::StringRef Function, llvm::StringRef Result,
                              llvm::ArrayRef<llvm::StringRef> Parameters) {
  return Index.matchesRecordPointers(Function, Result, Parameters);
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

llvm::Expected<Bytes> embeddedBTF(Bytes Image) {
  const std::string_view Raw(reinterpret_cast<const char *>(Image.data()),
                             Image.size());
  constexpr std::string_view Magic("\x9f\xeb\x01\x00", 4);
  Bytes Found;
  for (size_t Start = 0; Start < Raw.size();) {
    const size_t Pos =
        strings::detail::findByteSequence(Raw.substr(Start), Magic);
    if (Pos == std::string_view::npos)
      break;
    const Bytes Tail = Image.drop_front(Start + Pos);
    Start += Pos + Magic.size();
    if (auto Candidate = tableAt(Tail)) {
      if (!Found.empty())
        return llvm::createStringError("ambiguous embedded BTF tables");
      const auto *End =
          reinterpret_cast<const uint8_t *>(Candidate->Strings.end());
      Found = Tail.take_front(End - Tail.data());
    }
  }
  return Found;
}

static llvm::Expected<std::optional<Table>> baseTable(Bytes Data,
                                                      bool FlatImage) {
  if (FlatImage) {
    auto Payload = embeddedBTF(Data);
    if (!Payload)
      return Payload.takeError();
    if (Payload->empty())
      return std::nullopt;
    Data = *Payload;
  }
  auto Input = tableAt(Data);
  if (!Input)
    return llvm::createStringError("invalid .BTF header");
  return Input;
}

llvm::Expected<std::shared_ptr<const BTFIntegerCallIndex>>
indexEmbeddedBTFIntegerCalls(Bytes Image, unsigned PointerBytes) {
  auto Input = baseTable(Image, true);
  if (!Input)
    return Input.takeError();
  if (!*Input)
    return nullptr;
  return buildCallIndex(**Input, PointerBytes);
}

llvm::Expected<std::optional<BTFDataSection>>
readBTFDataSection(Bytes Data, bool FlatImage, llvm::StringRef Name) {
  if (Name.empty())
    return llvm::createStringError("missing BTF DATASEC name");
  auto Input = baseTable(Data, FlatImage);
  if (!Input)
    return Input.takeError();
  if (!*Input)
    return std::nullopt;
  return TableIndex(**Input).dataSection(Name);
}

llvm::Expected<BTFKernelInfo> readBTFKernelInfo(Bytes Data, bool FlatImage,
                                                unsigned WordBytes) {
  if (WordBytes != 4 && WordBytes != 8)
    return llvm::createStringError("unsupported kernel word width");
  auto Input = baseTable(Data, FlatImage);
  if (!Input)
    return Input.takeError();
  if (!*Input)
    return BTFKernelInfo{};
  TableIndex Index(**Input);
  auto Section = Index.dataSection(".data..percpu");
  if (!Section)
    return Section.takeError();
  return BTFKernelInfo{std::move(*Section), Index.nextBitArgs(WordBytes)};
}

llvm::Expected<BTFTypeImportStats> importBTFTypes(Bytes Data, TypeLibrary &Into,
                                                  bool FlatImage) {
  auto Input = baseTable(Data, FlatImage);
  if (!Input)
    return Input.takeError();
  if (!*Input)
    return BTFTypeImportStats{};
  return Reader(**Input, Into).run();
}

BTFModuleKind moduleBTFKind(Bytes Module) {
  if (tableAt(Module, true))
    return BTFModuleKind::Split;
  return tableAt(Module) ? BTFModuleKind::Standalone : BTFModuleKind::Invalid;
}

llvm::Expected<BTFTypeImportStats> importModuleBTFTypes(Bytes Module,
                                                        TypeLibrary &Into) {
  // A split table has no string zero of its own. Even its smallest IDs
  // can belong to the kernel, so never interpret it as a local graph.
  if (tableAt(Module, true))
    return BTFTypeImportStats{};
  auto Input = tableAt(Module);
  if (!Input)
    return llvm::createStringError("invalid .BTF header");
  return Reader(*Input, Into).run({}, /*StandaloneModule=*/true);
}

static llvm::Expected<BTFTypeImportStats>
readSplitTables(Bytes Base, Bytes Module, TypeLibrary &Into, bool FlatImage,
                std::optional<Table> Distilled) {
  auto Input = baseTable(Base, FlatImage);
  if (!Input)
    return Input.takeError();
  if (!*Input)
    return llvm::createStringError("no BTF in base kernel");
  auto Split = tableAt(Module, true);
  if (!Split)
    return llvm::createStringError("invalid or unsupported split .BTF header");
  return Reader(**Input, Into).run(Split, false, Distilled);
}

llvm::Expected<BTFTypeImportStats> importSplitBTFTypes(Bytes Base, Bytes Module,
                                                       TypeLibrary &Into,
                                                       bool FlatImage) {
  return readSplitTables(Base, Module, Into, FlatImage, std::nullopt);
}

llvm::Expected<BTFTypeImportStats>
importDistilledBTFTypes(Bytes Base, Bytes Distilled, Bytes Module,
                        TypeLibrary &Into, bool FlatImage) {
  auto Dictionary = tableAt(Distilled);
  if (!Dictionary || Dictionary->Strings.end() !=
                         reinterpret_cast<const char *>(Distilled.end()))
    return llvm::createStringError("invalid .BTF.base header");
  return readSplitTables(Base, Module, Into, FlatImage, Dictionary);
}

} // namespace neverd::types
