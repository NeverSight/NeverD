//===- WasmReader.h - Reading WebAssembly encodings -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The bytes of a part of a module and the encodings both its sections and
/// its code use: LEB128 numbers, vectors, names and value types. Every
/// failure names the file offset where it is.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_WASM_WASMREADER_H
#define NEVERD_LIB_LOADER_WASM_WASMREADER_H

#include "neverd/loader/Wasm/WasmModule.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/ConvertUTF.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdint>
#include <string>

namespace neverd::wasm::detail {

inline std::string hex(uint64_t Value) {
  std::string Text;
  llvm::raw_string_ostream(Text) << llvm::format_hex(Value, 0);
  return Text;
}

/// The bytes of one part of the module, with the file offset of the first,
/// so that every failure names where it is.
class Reader {
public:
  Reader(llvm::ArrayRef<uint8_t> Bytes, uint64_t Base)
      : Bytes(Bytes), Base(Base) {}

  bool done() const { return Pos == Bytes.size(); }
  uint64_t offset() const { return Base + Pos; }
  size_t left() const { return Bytes.size() - Pos; }

  llvm::Error fail(const llvm::Twine &Why) const {
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "WebAssembly module: at " + hex(offset()) +
                                       ": " + Why);
  }

  llvm::Expected<uint8_t> byte(const llvm::Twine &What) {
    if (done())
      return fail(What + " runs past its section");
    return Bytes[Pos++];
  }

  /// An unsigned LEB128 number of \p Bits bits.
  llvm::Expected<uint64_t> unsignedNumber(unsigned Bits,
                                          const llvm::Twine &What) {
    uint64_t Result = 0;
    for (unsigned Shift = 0;; Shift += 7) {
      if (Shift >= Bits)
        return fail(What + " is longer than a " + llvm::Twine(Bits) +
                    "-bit LEB128 number");
      auto B = byte(What);
      if (!B)
        return B.takeError();
      Result |= uint64_t(*B & 0x7F) << Shift;
      if (*B & 0x80)
        continue;
      // The last byte's bits past the number's width must be clear.
      if (Shift + 7 > Bits && (*B & 0x7F) >> (Bits - Shift))
        return fail(What + " sets bits past " + llvm::Twine(Bits));
      return Result;
    }
  }

  /// A signed LEB128 number of \p Bits bits.
  llvm::Expected<int64_t> signedNumber(unsigned Bits, const llvm::Twine &What) {
    uint64_t Result = 0;
    for (unsigned Shift = 0;; Shift += 7) {
      if (Shift >= Bits)
        return fail(What + " is longer than a " + llvm::Twine(Bits) +
                    "-bit LEB128 number");
      auto B = byte(What);
      if (!B)
        return B.takeError();
      Result |= uint64_t(*B & 0x7F) << Shift;
      if (*B & 0x80)
        continue;
      if (Shift + 7 > Bits) {
        // The bits past the number's width repeat its sign.
        const unsigned Used = Bits - Shift;
        const uint8_t Rest = (*B & 0x7F) >> (Used - 1);
        if (Rest != 0 && Rest != (0x7F >> (Used - 1)))
          return fail(What + " does not extend its sign past " +
                      llvm::Twine(Bits) + " bits");
      }
      if (Shift + 7 < 64 && (*B & 0x40))
        Result |= ~uint64_t(0) << (Shift + 7);
      if (Bits < 64)
        Result = uint64_t(int64_t(Result << (64 - Bits)) >> (64 - Bits));
      return int64_t(Result);
    }
  }

  llvm::Expected<uint32_t> index(const llvm::Twine &What) {
    auto Value = unsignedNumber(32, What);
    if (!Value)
      return Value.takeError();
    return uint32_t(*Value);
  }

  llvm::Expected<llvm::ArrayRef<uint8_t>> take(uint64_t Size,
                                               const llvm::Twine &What) {
    if (Size > left())
      return fail(What + " of " + llvm::Twine(Size) +
                  " bytes runs past its section");
    auto Taken = Bytes.slice(Pos, Size);
    Pos += Size;
    return Taken;
  }

  /// A vector's length, which can be no more than \p Max and no more than the
  /// bytes left, since each element takes at least one.
  llvm::Expected<uint32_t> count(uint64_t Max, const llvm::Twine &What) {
    auto Count = unsignedNumber(32, What);
    if (!Count)
      return Count.takeError();
    if (*Count > Max)
      return fail(llvm::Twine(*Count) + " " + What + " is more than the " +
                  llvm::Twine(Max) + " this reader reads");
    if (*Count > left())
      return fail(llvm::Twine(*Count) + " " + What +
                  " cannot fit in the bytes left");
    return uint32_t(*Count);
  }

  llvm::Expected<std::string> name(const llvm::Twine &What) {
    auto Size = unsignedNumber(32, What);
    if (!Size)
      return Size.takeError();
    auto Text = take(*Size, What);
    if (!Text)
      return Text.takeError();
    const auto *Start = reinterpret_cast<const llvm::UTF8 *>(Text->data());
    if (!llvm::isLegalUTF8String(&Start, Start + Text->size()))
      return fail(What + " is not UTF-8");
    return std::string(Text->begin(), Text->end());
  }

private:
  llvm::ArrayRef<uint8_t> Bytes;
  uint64_t Base = 0;
  size_t Pos = 0;
};

inline llvm::Expected<ValueType> valueType(Reader &R, const llvm::Twine &What) {
  auto Code = R.byte(What);
  if (!Code)
    return Code.takeError();
  switch (*Code) {
  case uint8_t(ValueType::I32):
  case uint8_t(ValueType::I64):
  case uint8_t(ValueType::F32):
  case uint8_t(ValueType::F64):
  case uint8_t(ValueType::V128):
  case uint8_t(ValueType::FuncRef):
  case uint8_t(ValueType::ExternRef):
    return ValueType(*Code);
  default:
    return R.fail(What + " " + hex(*Code) +
                  " is no value type this reader reads (a typed reference "
                  "or another proposal's)");
  }
}

inline bool isReference(ValueType Type) {
  return Type == ValueType::FuncRef || Type == ValueType::ExternRef;
}

inline llvm::Expected<ValueType> referenceType(Reader &R,
                                               const llvm::Twine &What) {
  auto Type = valueType(R, What);
  if (!Type)
    return Type.takeError();
  if (!isReference(*Type))
    return R.fail(What + " is no reference type");
  return *Type;
}

} // namespace neverd::wasm::detail

#endif // NEVERD_LIB_LOADER_WASM_WASMREADER_H
