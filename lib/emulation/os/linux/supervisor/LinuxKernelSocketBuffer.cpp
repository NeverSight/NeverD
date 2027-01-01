//===- LinuxKernelSocketBuffer.cpp - Guest sk_buff cursors ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The LP64 kernel stores head and data as pointers, tail and end as
/// unsigned offsets from head. These operations adjust metadata only.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelReader.h"

#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using Layout = KernelSocketBufferLayout;
struct Field {
  llvm::StringRef Name;
  uint32_t Layout::*Offset;
  uint32_t Width;
};

// Declaration order is stable. Intervening fields and padding vary with
// the build, so every offset comes from the caller's matching type.
constexpr Field Fields[] = {
    {"len", &Layout::Length, 4}, {"data_len", &Layout::DataLength, 4},
    {"tail", &Layout::Tail, 4},  {"end", &Layout::End, 4},
    {"head", &Layout::Head, 8},  {"data", &Layout::Data, 8}};
} // namespace

llvm::Expected<KernelSocketBufferLayout>
KernelSocketBufferLayout::decode(const llvm::json::Value &Input) {
  const auto *O = Input.getAsObject();
  if (!O || O->size() != 1 + std::size(Fields) || !O->get("size"))
    return failure("sk_buff_layout requires size, len, data_len, tail, end, "
                   "head and data");
  auto Size = execution_json::number(O->get("size"), "sk_buff_layout.size");
  if (!Size)
    return Size.takeError();
  if (!*Size || *Size > UINT32_MAX || *Size % 8)
    return failure("invalid LP64 sk_buff_layout size");
  Layout Result{};
  Result.Size = uint32_t(*Size);
  uint64_t PreviousEnd = 0;
  for (const auto &F : Fields) {
    auto Offset = execution_json::number(O->get(F.Name), F.Name);
    if (!Offset)
      return Offset.takeError();
    if (*Offset < PreviousEnd || *Offset % F.Width || *Offset > *Size - F.Width)
      return failure("invalid sk_buff_layout offset for " + F.Name);
    Result.*F.Offset = uint32_t(*Offset);
    PreviousEnd = *Offset + F.Width;
  }
  return Result;
}

llvm::json::Object KernelSocketBufferLayout::report() const {
  llvm::json::Object O{{"size", Size}};
  for (const auto &F : Fields)
    O[F.Name] = this->*F.Offset;
  return O;
}

llvm::Expected<uint64_t> KernelServices::socketBufferCall(ExecutionBackend &CPU,
                                                          llvm::StringRef Name,
                                                          uint64_t Address,
                                                          uint32_t Count) {
  if (!SocketBuffer)
    return failure(Name + " requires sk_buff_layout");
  const auto &L = *SocketBuffer;
  if (!Address || Address % 8 || Address > UINT64_MAX - L.Size)
    return failure("invalid sk_buff address");

  auto Length = readKernelWord<uint32_t>(CPU, Address + L.Length, Transferred,
                                         "sk_buff.len");
  if (!Length)
    return Length.takeError();
  const bool Trim = Name == "skb_trim", Pull = Name == "skb_pull";
  // These paths need only len. In particular an overlong pull returns
  // NULL without modifying the buffer or inspecting its fragments.
  if ((Pull && Count > *Length) || (Trim && Count >= *Length))
    return 0;

  auto Nonlinear = readKernelWord<uint32_t>(CPU, Address + L.DataLength,
                                            Transferred, "sk_buff.data_len");
  if (!Nonlinear)
    return Nonlinear.takeError();
  if (*Nonlinear > *Length)
    return failure("sk_buff data_len exceeds len");
  const uint32_t Linear = *Length - *Nonlinear;
  if ((Trim || Name == "skb_put") && *Nonlinear)
    return failure(Name + " requires a linear sk_buff");
  if (Pull && Count > Linear)
    return failure("skb_pull would enter fragmented data");
  auto Tail = readKernelWord<uint32_t>(CPU, Address + L.Tail, Transferred,
                                       "sk_buff.tail");
  if (!Tail)
    return Tail.takeError();
  auto End = readKernelWord<uint32_t>(CPU, Address + L.End, Transferred,
                                      "sk_buff.end");
  if (!End)
    return End.takeError();
  auto Head =
      readKernelWord(CPU, Address + L.Head, Transferred, "sk_buff.head");
  if (!Head)
    return Head.takeError();
  auto Data =
      readKernelWord(CPU, Address + L.Data, Transferred, "sk_buff.data");
  if (!Data)
    return Data.takeError();
  if (!*Head || *Head > UINT64_MAX - *End || *Tail > *End || Linear > *Tail ||
      *Data != *Head + (*Tail - Linear))
    return failure("inconsistent sk_buff head, data, tail, end or length");

  const bool Put = Name == "skb_put";
  const bool Push = Name == "skb_push";
  if (Put && Count > *End - *Tail)
    return failure("skb_put exceeds tailroom");
  if (Push && Count > *Data - *Head)
    return failure("skb_push exceeds headroom");
  if ((Put || Push) && Count > UINT32_MAX - *Length)
    return failure("sk_buff length overflow");

  // Validate both writes and their combined budget before changing either
  // field. Payload bytes, fragments and unrelated header fields stay intact.
  uint8_t NewLength[4], Cursor[8];
  const bool MoveTail = Put || Trim;
  const size_t Width = MoveTail ? 4 : 8;
  if (Width + sizeof(NewLength) >
      limits::emulation::kLinuxKernelMaxServiceBytes - Transferred)
    return failure("kernel memory helper budget exhausted");
  auto Writable = CPU.canAccess(Address + L.Length, sizeof(NewLength), Write);
  if (!Writable)
    return Writable.takeError();
  if (!*Writable)
    return failure("sk_buff.len is not writable");
  const uint32_t NewSize = Trim   ? Count
                           : Pull ? *Length - Count
                                  : *Length + Count;
  llvm::support::endian::write32le(NewLength, NewSize);
  uint64_t Result;
  if (MoveTail) {
    const uint32_t Next = Put ? *Tail + Count : *Tail - (*Length - Count);
    llvm::support::endian::write32le(Cursor, Next);
    Result = *Head + *Tail;
  } else {
    Result = Pull ? *Data + Count : *Data - Count;
    llvm::support::endian::write64le(Cursor, Result);
  }
  if (auto E =
          store(CPU, Address + (MoveTail ? L.Tail : L.Data), {Cursor, Width}))
    return std::move(E);
  if (auto E = store(CPU, Address + L.Length, NewLength))
    return std::move(E);
  return Result;
}
} // namespace neverd::emulation::linux_supervisor
