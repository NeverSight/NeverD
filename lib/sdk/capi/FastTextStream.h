//===- FastTextStream.h - The route's text for a writer --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The stream the fast route writes a whole image's text to when a caller
/// takes it in pieces (writeFastDecompile).
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_SDK_CAPI_FASTTEXTSTREAM_H
#define NEVERD_LIB_SDK_CAPI_FASTTEXTSTREAM_H

#include "FastSessionLoad.h"

#include "neverd/sdk/Limits.h"

#include "llvm/Support/raw_ostream.h"

#include <cstddef>
#include <cstdint>

namespace neverd::sdk {

/// Gives what is written to it to a caller's writer, in pieces.
class FastTextStream final : public llvm::raw_ostream {
public:
  FastTextStream(FastTextWrite Write, void *Context)
      : Write(Write), Context(Context) {
    SetBufferSize(kFastTextWriteBytes);
  }
  ~FastTextStream() override { flush(); }

private:
  void write_impl(const char *Bytes, size_t Size) override {
    Write(Context, Bytes, Size);
    Position += Size;
  }
  uint64_t current_pos() const override { return Position; }

  FastTextWrite Write;
  void *Context;
  uint64_t Position = 0;
};

} // namespace neverd::sdk

#endif // NEVERD_LIB_SDK_CAPI_FASTTEXTSTREAM_H
