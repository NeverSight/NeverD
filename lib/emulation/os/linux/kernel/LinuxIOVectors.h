//===- LinuxIOVectors.h - Imported Linux I/O buffers -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Import guest LP64 metadata once. A suspended operation owns its ranges,
/// but checks payload permissions only when the provider transfers data.
#ifndef NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXIOVECTORS_H
#define NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXIOVECTORS_H

#include "LinuxKernel.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <optional>
#include <variant>

namespace neverd::emulation::linux_model {
struct GuestRange {
  uint64_t Address;
  uint64_t Size;
  uint64_t guestAddress() const { return Address; }
};
struct GuestBuffers {
  GuestBuffers() = default;
  GuestBuffers(uint64_t Address, uint64_t Length)
      : Ranges{{Address, Length}}, Size(Length) {}
  llvm::SmallVector<GuestRange, 1> Ranges;
  uint64_t Size = 0;
  bool Vectored = false;

  /// All-or-nothing offline transports preflight exactly the transferred
  /// prefix before accessing any bytes. A short receive can end mid-range.
  llvm::Expected<bool> accessible(ExecutionBackend &CPU, uint64_t Count,
                                  unsigned Access) const;
  llvm::Error scatter(ExecutionBackend &CPU,
                      llvm::ArrayRef<uint8_t> Bytes) const;
  llvm::Error gather(ExecutionBackend &CPU,
                     llvm::MutableArrayRef<uint8_t> Bytes) const;
};

/// A provider can supply several records to one read. Track both the
/// current range and the partial destination offset across record boundaries.
class ReadCursor {
  llvm::ArrayRef<GuestRange> Ranges;
  uint64_t Offset = 0;

public:
  explicit ReadCursor(const GuestBuffers &Output) : Ranges(Output.Ranges) {}
  /// Returns the actual copied prefix, stopping at the first inaccessible
  /// page. Each provider decides which records were consumed on a short copy.
  llvm::Expected<size_t> store(ExecutionBackend &CPU,
                               const MemoryLayout &Layout,
                               llvm::ArrayRef<uint8_t> Bytes);
};

struct WriteBuffer {
  std::variant<uint64_t, llvm::StringRef> Source;
  uint64_t Size;
  uint64_t guestAddress() const { return std::get<uint64_t>(Source); }
};
/// Import all LP64 vector metadata before any provider or payload effect.
/// Returns the capped total or a negative guest errno. Buffers is initially
/// empty and is only usable after a nonnegative result.
llvm::Expected<int64_t>
importGuestBuffers(ExecutionBackend &CPU, uint64_t Address, uint32_t Count,
                   const MemoryLayout &Layout,
                   const std::optional<LinuxKernelOptions> &Kernel,
                   GuestBuffers &Buffers);
llvm::Expected<int64_t>
importWriteBuffers(ExecutionBackend &CPU, uint64_t Address, uint32_t Count,
                   const MemoryLayout &Layout,
                   const std::optional<LinuxKernelOptions> &Kernel,
                   llvm::SmallVectorImpl<WriteBuffer> &Buffers);
/// Trusted model-owned bytes have no guest descriptor/payload memory to read.
/// Retain borrowed views with the same cumulative Linux write size cap.
void materializeWriteBuffers(llvm::ArrayRef<llvm::StringRef> Bytes,
                             const MemoryLayout &Layout,
                             llvm::SmallVectorImpl<WriteBuffer> &Buffers);
} // namespace neverd::emulation::linux_model
#endif // NEVERD_EMULATION_OS_LINUX_KERNEL_LINUXIOVECTORS_H
