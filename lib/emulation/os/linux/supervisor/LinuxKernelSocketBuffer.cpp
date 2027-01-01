//===- LinuxKernelSocketBuffer.cpp - Guest sk_buff cursors ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Linux stores tail and end as pointers on i386 and as unsigned offsets
/// from head on LP64. Packet reads stay inside the linear allocation.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelReader.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
namespace {
using Layout = KernelSocketBufferLayout;
struct Field {
  llvm::StringRef Name;
  uint32_t Layout::*Offset;
  bool PointerWidth;
};

// Declaration order is stable. Intervening fields and padding vary with
// the build, so every offset comes from the caller's matching type.
constexpr Field Fields[] = {
    {"len", &Layout::Length, false}, {"data_len", &Layout::DataLength, false},
    {"tail", &Layout::Tail, false},  {"end", &Layout::End, false},
    {"head", &Layout::Head, true},   {"data", &Layout::Data, true}};
} // namespace

llvm::Expected<KernelSocketBufferLayout>
KernelSocketBufferLayout::decode(const llvm::json::Value &Input,
                                 unsigned WordSize) {
  const auto *O = Input.getAsObject();
  if (!O || O->size() != 1 + std::size(Fields) || !O->get("size"))
    return failure("sk_buff_layout requires size, len, data_len, tail, end, "
                   "head and data");
  auto Size = execution_json::number(O->get("size"), "sk_buff_layout.size");
  if (!Size)
    return Size.takeError();
  if (!*Size || *Size > UINT32_MAX || *Size % WordSize)
    return failure("invalid sk_buff_layout size");
  Layout Result{};
  Result.Size = uint32_t(*Size);
  uint64_t PreviousEnd = 0;
  for (const auto &F : Fields) {
    auto Offset = execution_json::number(O->get(F.Name), F.Name);
    if (!Offset)
      return Offset.takeError();
    const unsigned Width = F.PointerWidth ? WordSize : 4;
    if (*Offset < PreviousEnd || *Offset % Width || *Offset > *Size - Width)
      return failure("invalid sk_buff_layout offset for " + F.Name);
    Result.*F.Offset = uint32_t(*Offset);
    PreviousEnd = *Offset + Width;
  }
  return Result;
}

llvm::json::Object KernelSocketBufferLayout::report() const {
  llvm::json::Object O{{"size", Size}};
  for (const auto &F : Fields)
    O[F.Name] = this->*F.Offset;
  return O;
}

namespace {
// The fourth fixed argument is on the stack with i386 regparm(3).
llvm::Expected<uint64_t> fourthArgument(ExecutionBackend &CPU,
                                        const IntegerABI &ABI) {
  auto SP = CPU.readRegister(ABI.info().StackPointer);
  if (!SP)
    return SP.takeError();
  return ABI.readArgument(CPU, (*SP)[0], 3);
}

struct PacketTail {
  uint64_t Address;
  uint32_t Cursor, Length, Room;
};

llvm::Expected<uint64_t>
appendAttribute(KernelServices &S, ExecutionBackend &CPU, const IntegerABI &ABI,
                llvm::StringRef Name, llvm::ArrayRef<uint64_t> Args,
                PacketTail Tail) {
  using namespace llvm::support::endian;
  const bool Reserve = Name.starts_with("nla_reserve");
  const bool Raw = Name.ends_with("_nohdr");
  const uint32_t Size = uint32_t(Args[Raw ? 1 : 2]);
  constexpr uint32_t Header = 4;
  if (Size > INT32_MAX - 3 || (!Raw && Size > UINT16_MAX - Header))
    return failure("invalid netlink attribute length");

  // x86 and arm64 select HAVE_EFFICIENT_UNALIGNED_ACCESS. The 64bit
  // helpers therefore use the ordinary alignment and ignore padattr.
  const uint32_t Length = Size + (Raw ? 0 : Header);
  const uint32_t Total = (Length + 3) & ~3u;
  if (Total > Tail.Room)
    return Reserve ? 0 : uint32_t(-90); // -EMSGSIZE
  if (!Total)
    return Reserve ? Tail.Address : 0;
  if (Total > UINT32_MAX - Tail.Length)
    return failure("sk_buff length overflow");
  if (Total > limits::emulation::kLinuxKernelMaxServiceBytes - S.Transferred)
    return failure("kernel memory helper budget exhausted");
  const auto &L = *S.SocketBuffer;
  const auto Packet = Args[0];
  auto Overlaps = [](uint64_t A, uint32_t N, uint64_t B, uint32_t M) {
    return A < B ? B - A < N : A - B < M;
  };
  if (Overlaps(Tail.Address, Total, Packet, L.Size))
    return failure("netlink attribute overlaps sk_buff metadata");

  std::vector<uint8_t> Encoded(Total);
  if (!Raw) {
    write16le(Encoded.data(), uint16_t(Length));
    write16le(Encoded.data() + 2, uint16_t(Args[1]));
  }
  if (!Reserve && Size) {
    uint64_t Source = Args[2];
    if (!Raw) {
      auto Pointer = fourthArgument(CPU, ABI);
      if (!Pointer)
        return Pointer.takeError();
      Source = *Pointer;
    }
    if (Overlaps(Source, Size, Tail.Address, Total) ||
        Overlaps(Source, Size, Packet + L.Length, 4) ||
        Overlaps(Source, Size, Packet + L.Tail, 4))
      return failure("overlapping netlink attribute source");
    if (auto E = readKernelBytes(
            CPU, Source,
            llvm::MutableArrayRef(Encoded).slice(Raw ? 0 : Header, Size),
            S.Transferred, "netlink attribute source"))
      return std::move(E);
  }

  uint8_t Next[4], NewLength[4];
  write32le(Next, Tail.Cursor + Total);
  write32le(NewLength, Tail.Length + Total);
  llvm::SmallVector<BackingPatch, 4> Patches{{Packet + L.Tail, Next},
                                             {Packet + L.Length, NewLength}};
  if (Reserve && !Raw) {
    // A typed reservation leaves its payload for the caller. A raw
    // reservation clears the complete aligned range.
    Patches.push_back(
        {Tail.Address, llvm::ArrayRef(Encoded).take_front(Header)});
    if (Length != Total)
      Patches.push_back(
          {Tail.Address + Length, llvm::ArrayRef(Encoded).drop_front(Length)});
  } else {
    Patches.push_back({Tail.Address, Encoded});
  }
  if (auto E = S.storePatches(CPU, Patches))
    return std::move(E);
  return Reserve ? Tail.Address : 0;
}
} // namespace

llvm::Expected<uint64_t>
KernelServices::socketBufferCall(ExecutionBackend &CPU, const IntegerABI &ABI,
                                 llvm::StringRef Name,
                                 llvm::ArrayRef<uint64_t> Args) {
  const uint64_t Address = Args[0];
  const uint32_t Count = uint32_t(Args[1]);
  if (Name == "__netdev_alloc_skb") {
    if (!SKBAllocator)
      return failure("__netdev_alloc_skb requires skb_allocator");
    return SKBAllocator->allocate(*this, CPU, Count, uint32_t(Args[2]),
                                  Address);
  }
  if (Name == "__alloc_skb") {
    if (!SKBAllocator)
      return failure("__alloc_skb requires skb_allocator");
    auto Node = fourthArgument(CPU, ABI);
    if (!Node)
      return Node.takeError();
    if (uint32_t(Args[2]) || int32_t(*Node) != -1)
      return failure("__alloc_skb requires zero flags and NUMA_NO_NODE");
    return SKBAllocator->allocate(*this, CPU, uint32_t(Address), Count);
  }
  if (!SocketBuffer)
    return failure(Name + " requires sk_buff_layout");
  const auto &L = *SocketBuffer;
  const bool Small = CPU.architecture() == GuestArchitecture::X86;
  const uint64_t Max = Small ? UINT32_MAX : UINT64_MAX;
  if (!Address || Address % (Small ? 4 : 8) || Address > Max - L.Size)
    return failure("invalid sk_buff address");

  auto Length = readKernelWord<uint32_t>(CPU, Address + L.Length, Transferred,
                                         "sk_buff.len");
  if (!Length)
    return Length.takeError();
  const bool Copy = Name == "skb_copy_bits";
  const int64_t Offset = int32_t(Args[1]);
  uint32_t Bytes = 0;
  if (Copy) {
    auto Size = fourthArgument(CPU, ABI);
    if (!Size)
      return Size.takeError();
    Bytes = uint32_t(*Size);
    if (Bytes > INT32_MAX || *Length > INT32_MAX)
      return failure("skb_copy_bits requires nonnegative int lengths");
    if (Offset + Bytes > *Length)
      return uint32_t(-14); // -EFAULT, even if the destination is unmapped.
    if (!Bytes)
      return 0;
  }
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
      readKernelPointer(CPU, Address + L.Head, Transferred, "sk_buff.head");
  if (!Head)
    return Head.takeError();
  auto Data =
      readKernelPointer(CPU, Address + L.Data, Transferred, "sk_buff.data");
  if (!Data)
    return Data.takeError();
  const uint64_t Base = Small ? 0 : *Head;
  if (!*Head || Base > Max - *End || *Tail > *End || *Data < *Head ||
      *Data > Base + *Tail || Base + *Tail - *Data != Linear)
    return failure("inconsistent sk_buff head, data, tail, end or length");

  if (Copy) {
    // Negative offsets address headroom. Reject unsupported ranges before
    // writing a prefix to the destination.
    if (Offset < 0 && uint64_t(-Offset) > *Data - *Head)
      return failure("skb_copy_bits exceeds headroom");
    if (Offset + Bytes > Linear)
      return failure("skb_copy_bits would enter fragmented data");
    const uint64_t From = *Data + Offset, To = Args[2];
    if ((From < To ? To - From : From - To) < Bytes)
      return failure("overlapping skb_copy_bits arguments");
    if (Bytes >
        (limits::emulation::kLinuxKernelMaxServiceBytes - Transferred) / 2)
      return failure("kernel memory helper budget exhausted");
    std::vector<uint8_t> Payload(Bytes);
    if (auto E =
            readKernelBytes(CPU, From, Payload, Transferred, "sk_buff payload"))
      return std::move(E);
    if (auto E = store(CPU, To, Payload))
      return std::move(E);
    return 0;
  }

  if (Name.starts_with("nla_")) {
    if (*Nonlinear && Name.ends_with("_nohdr") && !Count)
      return failure(Name + " requires a linear sk_buff for an empty append");
    return appendAttribute(
        *this, CPU, ABI, Name, Args,
        {Base + *Tail, *Tail, *Length, *Nonlinear ? 0u : *End - *Tail});
  }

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
  const size_t Width = MoveTail || Small ? 4 : 8;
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
    Result = Base + *Tail;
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
