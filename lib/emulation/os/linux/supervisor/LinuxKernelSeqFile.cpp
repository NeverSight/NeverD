//===- LinuxKernelSeqFile.cpp - Linux seq_file output in guest RAM ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A driver show callback owns an existing seq_file. Use its LP64 prefix
/// (buf, size, from, count) directly so that inline checks and later calls
/// observe the same overflow marker. Buffer growth belongs to the reader.

#include "LinuxKernelPrint.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace limits::emulation;

llvm::Error readBytes(KernelServices &Services, ExecutionBackend &CPU,
                      uint64_t Address, llvm::MutableArrayRef<uint8_t> Data) {
  if (Data.size() > kLinuxKernelMaxServiceBytes - Services.Transferred)
    return failure("kernel memory helper budget exhausted");
  auto Readable = CPU.canAccess(Address, Data.size(), Read);
  if (!Readable)
    return Readable.takeError();
  if (!*Readable)
    return failure("seq_file source is not readable");
  if (auto E = CPU.read(Address, Data))
    return E;
  Services.Transferred += Data.size();
  return llvm::Error::success();
}
} // namespace

llvm::Expected<uint64_t> appendSeqFile(KernelServices &S, ExecutionBackend &CPU,
                                       llvm::StringRef Name, NextWord Next) {
  using namespace llvm::support::endian;
  auto Address = Next();
  if (!Address)
    return Address.takeError();
  uint8_t Header[32];
  if (!*Address || *Address % 8 || *Address > UINT64_MAX - sizeof(Header))
    return failure("invalid seq_file address");
  if (auto E = readBytes(S, CPU, *Address, Header))
    return std::move(E);
  const uint64_t Buffer = read64le(Header);
  const uint64_t Size = read64le(Header + 8);
  const uint64_t Count = read64le(Header + 24);
  if (Count > Size || (Size && !Buffer) || Size > UINT64_MAX - Buffer ||
      (Size && Buffer < *Address + sizeof(Header) && *Address < Buffer + Size))
    return failure("invalid seq_file buffer or count");
  const auto Available = Size - Count;
  const auto Dest = Buffer + Count;
  if (!Available && (Name == "seq_printf" || Name == "seq_putc"))
    return 0;

  std::string Output;
  uint64_t Added = 0, Result = 0;
  if (Name == "seq_printf") {
    if (Available > INT_MAX)
      return failure("kernel format size exceeds INT_MAX");
    auto Rendered = renderNext(S, CPU, Next);
    if (!Rendered)
      return Rendered.takeError();
    // vsnprintf leaves a terminated prefix even when the record overflows.
    Added = std::min<uint64_t>(Rendered->size(), Available);
    Output = std::move(*Rendered);
    if (Output.size() >= Available)
      Output.resize(Available - 1);
    Output.push_back('\0');
  } else {
    auto Value = Next();
    if (!Value)
      return Value.takeError();
    if (Name == "seq_putc") {
      Output.push_back(char(*Value));
      Added = 1;
    } else if (Name == "seq_write") {
      auto Length = Next();
      if (!Length)
        return Length.takeError();
      if (*Length >= Available) {
        Added = Available;
        Result = UINT64_MAX;
      } else if (*Length) {
        if (*Length > kLinuxKernelMaxServiceBytes - S.Transferred)
          return failure("kernel memory helper budget exhausted");
        if ((Dest > *Value ? Dest - *Value : *Value - Dest) < *Length)
          return failure("overlapping seq_write arguments");
        Output.resize(*Length);
        if (auto E = readBytes(
                S, CPU, *Value,
                {reinterpret_cast<uint8_t *>(Output.data()), Output.size()}))
          return std::move(E);
        Added = *Length;
      }
    } else if (Name == "seq_puts" || Name == "__seq_puts") {
      auto Text = S.string(CPU, *Value, kLinuxKernelMaxServiceBytes);
      if (!Text)
        return Text.takeError();
      Added = std::min<uint64_t>(Text->size(), Available);
      if (Text->size() < Available) {
        if ((Dest > *Value ? Dest - *Value : *Value - Dest) < Text->size())
          return failure("overlapping seq_puts arguments");
        Output = std::move(*Text);
      }
    } else
      return failure("unmodeled kernel import: " + Name);
  }
  // Validate count before publishing a record. seq_puts and seq_write
  // publish no bytes on overflow. A single seq_putc can fill the last byte.
  uint8_t Field[8];
  if (Added) {
    auto Writable = CPU.canAccess(*Address + 24, sizeof(Field), Write);
    if (!Writable)
      return Writable.takeError();
    if (!*Writable)
      return failure("seq_file count is not writable");
    if (Output.size() + sizeof(Field) >
        kLinuxKernelMaxServiceBytes - S.Transferred)
      return failure("kernel memory helper budget exhausted");
  }
  if (!Output.empty())
    if (auto E = S.store(CPU, Dest, llvm::arrayRefFromStringRef(Output)))
      return std::move(E);
  if (Added) {
    write64le(Field, Count + Added);
    if (auto E = S.store(CPU, *Address + 24, Field))
      return std::move(E);
  }
  return Result;
}
} // namespace neverd::emulation::linux_supervisor
