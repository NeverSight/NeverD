//===- LinuxKernelStrings.cpp - Bounded kernel strings and comparisons ----===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read ordinary guest RAM a page at a time. A terminator or first differing
/// byte ends a scan before a following unmapped page can cause an error.

#include "LinuxKernelImage.h"
#include "LinuxKernelReader.h"

#include "neverd/emulation/AddressSpace.h"

#include "llvm/ADT/SmallVector.h"

#include <bitset>

namespace neverd::emulation::linux_supervisor {
using namespace limits::emulation;

namespace {
uint8_t kernelLower(uint8_t C) {
  if ((C >= 'A' && C <= 'Z') || (C >= 0xc0 && C <= 0xde && C != 0xd7))
    return C + 32;
  return C;
}

struct ScanEnd {
  uint64_t Offset;
  uint8_t Byte;
};

// Offset == Count means that the bound was reached without a match.
template <typename Predicate>
llvm::Expected<ScanEnd> scanUntil(ExecutionBackend &CPU, uint64_t &Transferred,
                                  uint64_t Address, uint64_t Count,
                                  Predicate Stop) {
  Reader Input(CPU, Address);
  for (uint64_t Done = 0; Done < Count;) {
    auto Limit =
        std::min(Count - Done, kLinuxKernelMaxServiceBytes - Transferred);
    if (!Limit)
      return failure("kernel string read budget exhausted");
    auto Chunk = Input.peek(Limit);
    if (!Chunk)
      return Chunk.takeError();
    for (auto Byte : *Chunk) {
      ++Transferred;
      if (Stop(Byte))
        return ScanEnd{Done, Byte};
      ++Done;
    }
    Input.advance(Chunk->size());
  }
  return ScanEnd{Count, 0};
}

llvm::Expected<uint64_t> findSubstring(ExecutionBackend &CPU,
                                       uint64_t &Transferred, uint64_t Address,
                                       llvm::StringRef Needle, uint64_t Count,
                                       bool Bounded) {
  if (Needle.empty())
    return Address;
  if (Count < Needle.size())
    return 0;
  // Preserve partial matches across guest pages. The prefix table avoids
  // rescanning a long repeated prefix for each candidate in the input.
  auto Bytes = llvm::arrayRefFromStringRef(Needle);
  llvm::SmallVector<uint32_t, 32> Prefix;
  auto Extend = [&](uint32_t N, uint8_t Byte) {
    while (N && Bytes[N] != Byte)
      N = Prefix[N - 1];
    return N + unsigned(Bytes[N] == Byte);
  };
  Prefix.push_back(0);
  uint32_t N = 0;
  auto End = scanUntil(CPU, Transferred, Address, Count, [&](uint8_t Byte) {
    // Linux strnstr can match after an embedded NUL. Only strstr needs a
    // terminator. Build entries only for prefixes seen in the haystack.
    if (!Bounded && !Byte)
      return true;
    N = Extend(N, Byte);
    if (N == Bytes.size())
      return true;
    if (N > Prefix.size())
      Prefix.push_back(Extend(Prefix.back(), Bytes[N - 1]));
    return false;
  });
  if (!End)
    return End.takeError();
  return N == Bytes.size() ? Address + End->Offset + 1 - N : 0;
}

llvm::Expected<uint64_t> scanCharacterSet(KernelServices &Services,
                                          ExecutionBackend &CPU,
                                          llvm::StringRef Name, uint64_t A,
                                          uint64_t B) {
  auto &Transferred = Services.Transferred;
  uint64_t Source = A;
  if (Name == "strsep") {
    auto Cursor = readKernelWord(CPU, A, Transferred, "strsep cursor");
    if (!Cursor || !*Cursor)
      return Cursor;
    Source = *Cursor;
  }
  auto Chars = Services.string(CPU, B, UINT64_MAX);
  if (!Chars)
    return Chars.takeError();
  std::bitset<256> Members;
  for (uint8_t Byte : *Chars)
    Members.set(Byte);
  const bool Accept = Name == "strspn";
  auto End = scanUntil(CPU, Transferred, Source, UINT64_MAX, [&](uint8_t Byte) {
    return !Byte || Members[Byte] != Accept;
  });
  if (!End)
    return End.takeError();
  if (Accept || Name == "strcspn")
    return End->Offset;
  const auto At = Source + End->Offset;
  if (Name == "strpbrk")
    return End->Byte ? At : 0;
  // Check both writes before terminating the token. No delimiter means
  // the final field is returned and the caller's cursor becomes null.
  uint8_t Next[8];
  llvm::support::endian::write64le(Next, End->Byte ? At + 1 : 0);
  if (End->Byte) {
    if (sizeof(Next) + 1 > kLinuxKernelMaxServiceBytes - Transferred)
      return failure("kernel memory helper budget exhausted");
    auto Writable = CPU.canAccess(A, sizeof(Next), Write);
    if (!Writable)
      return Writable.takeError();
    if (!*Writable)
      return failure("kernel strsep cursor is not writable");
    if (auto E = Services.store(CPU, At, {0}))
      return std::move(E);
  }
  if (auto E = Services.store(CPU, A, Next))
    return std::move(E);
  return Source;
}

llvm::Expected<uint64_t> compareBytes(ExecutionBackend &CPU,
                                      uint64_t &Transferred,
                                      llvm::StringRef Name, uint64_t A,
                                      uint64_t B, uint64_t C) {
  const bool Sysfs = Name == "sysfs_streq";
  const bool FoldNUL = Name == "strcasecmp";
  const bool Fold = FoldNUL || Name == "strncasecmp";
  const bool ZeroTerminates =
      Name == "strcmp" || Name == "strncmp" || Sysfs || Fold;
  if (!ZeroTerminates && Name != "memcmp" && Name != "bcmp")
    return failure("unmodeled kernel import: " + Name);
  const uint64_t Count =
      Name == "strcmp" || Name == "strcasecmp" || Sysfs ? UINT64_MAX : C;
  Reader Left(CPU, A), Right(CPU, B);
  for (uint64_t Done = 0; Done < Count;) {
    const auto Budget = (kLinuxKernelMaxServiceBytes - Transferred) / 2;
    if (!Budget)
      return failure("kernel comparison budget exhausted");
    auto L = Left.peek(std::min(Budget, Count - Done));
    if (!L)
      return L.takeError();
    auto R = Right.peek(L->size());
    if (!R)
      return R.takeError();
    *L = L->take_front(R->size());
    for (size_t I = 0; I < L->size(); ++I) {
      auto X = (*L)[I], Y = (*R)[I];
      Transferred += 2;
      // strncasecmp stops on a NUL before converting either byte.
      if (Fold && (FoldNUL || (X && Y))) {
        X = kernelLower(X);
        Y = kernelLower(Y);
      }
      if (Sysfs && (X != Y || !X)) {
        if (X == Y)
          return 1;
        if (!((X == '\n' && !Y) || (Y == '\n' && !X)))
          return 0;
        // Only one extra newline on either side may precede the NUL.
        if (Transferred == kLinuxKernelMaxServiceBytes)
          return failure("kernel comparison budget exhausted");
        auto &Extra = X ? Left : Right;
        Extra.advance(I + 1);
        auto Last = Extra.peek(1);
        if (!Last)
          return Last.takeError();
        ++Transferred;
        return Last->front() == 0;
      }
      if (X != Y || (ZeroTerminates && !X))
        return uint32_t(int(X) - int(Y));
    }
    Right.advance(L->size());
    Left.advance(L->size());
    Done += L->size();
  }
  return 0;
}
} // namespace

llvm::Expected<bool>
KernelServices::matchesInput(ExecutionBackend &CPU, uint64_t Address,
                             llvm::ArrayRef<uint8_t> Expected,
                             llvm::StringRef Kind) {
  if (Expected.empty())
    return true;
  if (Expected.size() > kLinuxKernelMaxServiceBytes - Transferred)
    return failure("kernel memory helper budget exhausted");
  auto Readable = CPU.canAccess(Address, Expected.size(), Read);
  if (!Readable)
    return Readable.takeError();
  if (!*Readable)
    return failure(Kind + " source is not readable");
  std::vector<uint8_t> Actual(Expected.size());
  if (auto E = CPU.read(Address, Actual))
    return std::move(E);
  if (!Expected.equals(Actual))
    return false;
  Transferred += Expected.size();
  return true;
}

// Helpers with several outputs must not leave a partial result when a
// later destination is invalid. Check guest permissions before preparing
// the transaction because backing patches can also initialize read-only RAM.
llvm::Error KernelServices::storeWords(ExecutionBackend &CPU,
                                       llvm::ArrayRef<WordOutput> Outputs) {
  // A timer can move between two nonempty buckets. The two list
  // splices, its own links, expiry and flags must commit together.
  constexpr size_t MaxOutputs = 16;
  if (Outputs.empty() || Outputs.size() > MaxOutputs)
    return failure("invalid kernel word output count");

  uint8_t Data[MaxOutputs][4];
  llvm::SmallVector<BackingPatch, 4> Patches;
  for (const auto &Output : Outputs) {
    auto Address = Output.Address;
    if (!Address || Address % 4)
      return failure("expected an aligned kernel word output");
    for (const auto &Other : Patches)
      if (Other.Address == Address)
        return failure("overlapping kernel word outputs");

    auto &Word = Data[Patches.size()];
    llvm::support::endian::write32le(Word, Output.Value);
    Patches.push_back({Address, Word});
  }
  return storePatches(CPU, Patches);
}

llvm::Error KernelServices::storePatches(ExecutionBackend &CPU,
                                         llvm::ArrayRef<BackingPatch> Patches) {
  if (Patches.empty())
    return llvm::Error::success();
  uint64_t Total = 0;
  for (const auto &Patch : Patches) {
    if (Patch.Bytes.size() > kLinuxKernelMaxServiceBytes - Transferred - Total)
      return failure("kernel memory helper budget exhausted");
    Total += Patch.Bytes.size();
    auto Writable = CPU.canAccess(Patch.Address, Patch.Bytes.size(), Write);
    if (!Writable)
      return Writable.takeError();
    if (!*Writable)
      return failure("kernel helper destination is not writable");
  }
  auto Transaction = CPU.addressSpace()->prepareMappings({}, Patches);
  if (!Transaction)
    return Transaction.takeError();
  if (auto E = (*Transaction)->commit())
    return E;
  Transferred += Total;
  return llvm::Error::success();
}

llvm::Error KernelServices::store(ExecutionBackend &CPU, uint64_t Address,
                                  llvm::ArrayRef<uint8_t> Bytes) {
  if (Bytes.empty())
    return llvm::Error::success();
  if (Bytes.size() > kLinuxKernelMaxServiceBytes - Transferred)
    return failure("kernel memory helper budget exhausted");
  auto Writable = CPU.canAccess(Address, Bytes.size(), Write);
  if (!Writable)
    return Writable.takeError();
  if (!*Writable)
    return failure("kernel helper destination is not writable");
  if (auto E = CPU.write(Address, Bytes))
    return E;
  Transferred += Bytes.size();
  return llvm::Error::success();
}

llvm::Expected<std::string> KernelServices::string(ExecutionBackend &CPU,
                                                   uint64_t Address,
                                                   uint64_t Count) {
  return Reader(CPU, Address).text(Count, Transferred);
}

llvm::Expected<uint64_t>
KernelServices::duplicateText(ExecutionBackend &CPU, std::string Text,
                              uint32_t Flags, std::optional<uint64_t> Device) {
  Text.push_back('\0');
  auto Dest = Heap.allocate(CPU, Text.size(), Flags, Transferred, Device);
  if (!Dest || !*Dest)
    return Dest;
  if (auto E = store(CPU, *Dest, llvm::arrayRefFromStringRef(Text)))
    return std::move(E);
  return *Dest;
}

namespace {
// Attribute payloads can contain embedded NUL bytes. Only a final NUL
// is excluded from the two string helpers' source lengths.
llvm::Expected<uint64_t> copyAttribute(KernelServices &S, ExecutionBackend &CPU,
                                       llvm::StringRef Name,
                                       uint64_t Destination, uint64_t Attribute,
                                       uint64_t Capacity) {
  const bool Binary = Name == "nla_memcpy";
  const bool Checked = Name == "nla_strscpy";
  if (Binary) {
    Capacity = uint32_t(Capacity);
    if (Capacity > INT32_MAX)
      return failure("negative nla_memcpy count");
  }
  if (Checked && Capacity > UINT16_MAX)
    return failure("nla_strscpy size would trigger a kernel warning");

  auto Header =
      readKernelWord<uint32_t>(CPU, Attribute, S.Transferred, "nlattr header");
  if (!Header)
    return Header.takeError();
  const uint64_t Max =
      CPU.architecture() == GuestArchitecture::X86 ? UINT32_MAX : UINT64_MAX;
  const uint32_t Total = uint16_t(*Header);
  if (Total < 4 || Attribute > Max - (Total - 1))
    return failure("invalid netlink attribute length");
  if (!Capacity && (Binary || Checked))
    return Binary ? 0 : uint64_t(-7); // -E2BIG
  if (Capacity > kLinuxKernelMaxServiceBytes - S.Transferred)
    return failure("kernel memory helper budget exhausted");

  const uint64_t Source = Attribute + 4;
  uint32_t Payload = Total - 4;
  if (Capacity && Payload &&
      (Destination < Source ? Source - Destination < Capacity
                            : Destination - Source < Payload))
    return failure("overlapping netlink attribute copy");
  // Read the last byte even when the destination is too small to hold it.
  // Do not scan the intervening bytes on a truncated copy.
  uint8_t Last = 0;
  if (!Binary && Payload) {
    auto End = readKernelWord<uint8_t>(CPU, Source + Payload - 1, S.Transferred,
                                       "netlink attribute terminator");
    if (!End)
      return End.takeError();
    Last = *End;
    if (!Last)
      --Payload;
  }
  if (!Capacity)
    return Payload;

  const uint64_t Copy =
      std::min<uint64_t>(Payload, Binary ? Capacity : Capacity - 1);
  const bool IncludeLast = Last && Copy == Payload;
  const auto Prefix = Copy - IncludeLast;
  if (Prefix + Capacity > kLinuxKernelMaxServiceBytes - S.Transferred)
    return failure("kernel memory helper budget exhausted");
  std::vector<uint8_t> Output(Capacity);
  if (Prefix) {
    if (auto E = readKernelBytes(
            CPU, Source, llvm::MutableArrayRef(Output).take_front(Prefix),
            S.Transferred, "netlink attribute payload"))
      return std::move(E);
  }
  if (IncludeLast)
    Output[Copy - 1] = Last;
  if (auto E = S.store(CPU, Destination, Output))
    return std::move(E);
  if (Binary)
    return Copy;
  return Checked && Copy != Payload ? uint64_t(-7) : Payload;
}
} // namespace

llvm::Expected<uint64_t> KernelServices::stringCall(ExecutionBackend &CPU,
                                                    llvm::StringRef Name,
                                                    uint64_t A, uint64_t B,
                                                    uint64_t C) {
  if (Name == "nla_memcpy" || Name == "nla_strscpy" || Name == "nla_strlcpy")
    return copyAttribute(*this, CPU, Name, A, B, C);
  const bool Managed = Name == "devm_kstrdup";
  const bool Duplicate = Name == "kstrdup" || Name == "kstrndup" || Managed;
  if (Name == "strlen" || Name == "strnlen" || Duplicate) {
    const auto Source = Managed ? B : A;
    if (Duplicate && !Source)
      return 0;
    const bool Bounded = Name == "strnlen" || Name == "kstrndup";
    auto Text = string(CPU, Source, Bounded ? B : UINT64_MAX);
    if (!Text)
      return Text.takeError();
    if (!Duplicate)
      return Text->size();
    return duplicateText(CPU, std::move(*Text), Managed || Bounded ? C : B,
                         Managed ? std::optional(A) : std::nullopt);
  }
  if (Name == "strlcpy" || Name == "strlcat") {
    uint64_t Prefix = 0;
    if (Name == "strlcat") {
      auto Dest = string(CPU, A, C);
      if (!Dest)
        return Dest.takeError();
      Prefix = Dest->size();
      if (Prefix >= C)
        return failure("strlcat destination must end within its capacity");
    }
    // Both helpers return the full attempted length, even on truncation.
    auto Source = string(CPU, B, UINT64_MAX);
    if (!Source)
      return Source.takeError();
    const uint64_t Length = Prefix + Source->size();
    if (!C)
      return Length;
    const auto Size = std::min<uint64_t>(C - Prefix, Source->size() + 1);
    if (A < B ? B - A < Prefix + Size : A - B <= Source->size())
      return failure("overlapping kernel string copy arguments");
    Source->resize(Size - 1);
    Source->push_back('\0');
    if (auto E = store(CPU, A + Prefix, llvm::arrayRefFromStringRef(*Source)))
      return std::move(E);
    return Length;
  }
  if (Name == "strcpy" || Name == "strncpy") {
    const bool Bounded = Name == "strncpy";
    if (Bounded && C > kLinuxKernelMaxServiceBytes - Transferred)
      return failure("kernel memory helper budget exhausted");
    auto Text = string(CPU, B, Bounded ? C : UINT64_MAX);
    if (!Text)
      return Text.takeError();
    const auto Size = Bounded ? C : Text->size() + 1;
    const auto SourceSize = std::min<uint64_t>(Size, Text->size() + 1);
    if (A < B ? B - A < Size : A - B < SourceSize)
      return failure("overlapping kernel string copy arguments");
    if (Size > kLinuxKernelMaxServiceBytes - Transferred)
      return failure("kernel memory helper budget exhausted");
    Text->resize(Size, '\0');
    if (auto E = store(CPU, A, llvm::arrayRefFromStringRef(*Text)))
      return std::move(E);
    return A;
  }
  if (Name == "strscpy" || Name == "sized_strscpy") {
    if (!C || C > INT_MAX)
      return uint64_t(-7); // -E2BIG
    auto Text = string(CPU, B, C);
    if (!Text)
      return Text.takeError();
    const bool Truncated = Text->size() == C;
    if (Truncated)
      Text->pop_back();
    Text->push_back('\0');
    if (auto E = store(CPU, A, llvm::arrayRefFromStringRef(*Text)))
      return std::move(E);
    return Truncated ? uint64_t(-7) : Text->size() - 1;
  }
  const bool Memory =
      Name == "memchr" || Name == "memchr_inv" || Name == "memscan";
  if (Memory || Name == "strchr" || Name == "strnchr" || Name == "strchrnul") {
    const bool Invert = Name == "memchr_inv";
    const auto Count = Memory ? C : Name == "strnchr" ? B : UINT64_MAX;
    // The 5.10 implementation compares the full int, including its sign.
    const bool WideScan = Name == "memscan" && uint32_t(B) > UINT8_MAX;
    const auto Target = WideScan && !MemscanByte.value_or(true)
                            ? uint32_t(B)
                            : uint8_t(Name == "strnchr" ? C : B);
    auto End = scanUntil(CPU, Transferred, A, Count, [&](uint8_t Byte) {
      return (!Memory && !Byte) || ((Byte == Target) != Invert);
    });
    if (!End)
      return End.takeError();
    if (WideScan && !MemscanByte && End->Offset != Count)
      return failure("memscan requires an explicit gki for this search value");
    if (Name == "memscan" || Name == "strchrnul")
      return A + End->Offset;
    if (End->Offset == Count || (!Memory && End->Byte != Target))
      return 0;
    return A + End->Offset;
  }
  if (Name == "strrchr" || Name == "strim") {
    auto Text = string(CPU, A, UINT64_MAX);
    if (!Text)
      return Text.takeError();
    if (Name == "strrchr") {
      // arm64/lib/strrchr.S tests for the terminator before comparing
      // with the target. The generic Linux implementation compares first.
      if (!uint8_t(B))
        return CPU.architecture() == GuestArchitecture::AArch64
                   ? 0
                   : A + Text->size();
      const auto Pos = Text->rfind(char(B));
      return Pos == std::string::npos ? 0 : A + Pos;
    }
    if (Text->empty())
      return A;
    while (!Text->empty() && kernelSpace(Text->back()))
      Text->pop_back();
    if (auto E = store(CPU, A + Text->size(), {0}))
      return std::move(E);
    return A + (llvm::find_if_not(*Text, kernelSpace) - Text->begin());
  }
  if (Name == "skip_spaces") {
    auto End = scanUntil(CPU, Transferred, A, UINT64_MAX,
                         [](uint8_t Byte) { return !kernelSpace(Byte); });
    if (!End)
      return End.takeError();
    return A + End->Offset;
  }
  if (Name == "strstr" || Name == "strnstr") {
    auto Needle = string(CPU, B, UINT64_MAX);
    if (!Needle)
      return Needle.takeError();
    const bool Bounded = Name == "strnstr";
    return findSubstring(CPU, Transferred, A, *Needle, Bounded ? C : UINT64_MAX,
                         Bounded);
  }
  if (Name == "strsep" || Name == "strpbrk" || Name == "strspn" ||
      Name == "strcspn")
    return scanCharacterSet(*this, CPU, Name, A, B);
  if (Name == "check_signature") {
    const uint32_t Length = C;
    if (Length > INT32_MAX)
      return failure("negative BIOS signature length");
    if (Length && !IOMappings.contains(A))
      return failure("check_signature requires an active I/O mapping");
    auto Difference = compareBytes(CPU, Transferred, "memcmp", A, B, Length);
    if (!Difference)
      return Difference.takeError();
    return *Difference == 0;
  }
  return compareBytes(CPU, Transferred, Name, A, B, C);
}
} // namespace neverd::emulation::linux_supervisor
