//===- WasmModuleWriter.h - WebAssembly modules for tests -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Encode WebAssembly modules byte by byte, as tests of the module reader,
/// the code reader and the recovery build them.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LOADER_WASMMODULEWRITER_H
#define NEVERD_UNITTESTS_LOADER_WASMMODULEWRITER_H

#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

namespace wasm_test {

using Bytes = std::vector<uint8_t>;

inline Bytes unsignedLEB(uint64_t Value) {
  Bytes Out;
  do {
    uint8_t B = Value & 0x7F;
    Value >>= 7;
    if (Value)
      B |= 0x80;
    Out.push_back(B);
  } while (Value);
  return Out;
}

inline Bytes signedLEB(int64_t Value) {
  Bytes Out;
  for (;;) {
    const uint8_t B = Value & 0x7F;
    Value >>= 7;
    if ((Value == 0 && !(B & 0x40)) || (Value == -1 && (B & 0x40))) {
      Out.push_back(B);
      return Out;
    }
    Out.push_back(B | 0x80);
  }
}

inline Bytes operator+(Bytes Left, const Bytes &Right) {
  Left.insert(Left.end(), Right.begin(), Right.end());
  return Left;
}

inline Bytes name(const std::string &Text) {
  return unsignedLEB(Text.size()) + Bytes(Text.begin(), Text.end());
}

/// A vector of \p Elements, already encoded.
inline Bytes vec(std::initializer_list<Bytes> Elements) {
  Bytes Out = unsignedLEB(Elements.size());
  for (const Bytes &E : Elements)
    Out = Out + E;
  return Out;
}

inline Bytes section(uint8_t Id, const Bytes &Contents) {
  return Bytes{Id} + unsignedLEB(Contents.size()) + Contents;
}

inline Bytes header() {
  return {0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};
}

/// A function body: its local runs and code, which ends with `end`.
inline Bytes body(std::initializer_list<Bytes> Locals, const Bytes &Code) {
  const Bytes Body = vec(Locals) + Code;
  return unsignedLEB(Body.size()) + Body;
}

constexpr uint8_t I32 = 0x7F, I64 = 0x7E, F32 = 0x7D, F64 = 0x7C,
                  FuncType = 0x60, End = 0x0B;

} // namespace wasm_test

#endif // NEVERD_UNITTESTS_LOADER_WASMMODULEWRITER_H
