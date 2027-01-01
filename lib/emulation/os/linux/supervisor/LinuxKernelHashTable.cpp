//===- LinuxKernelHashTable.cpp - Empty guest rhashtables ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Bounded LP64 subset of lib/rhashtable.c for modules which create an
/// empty table at registration and destroy it without inserting objects.

#include "../../../runtime/ExecutionJSONParsing.h"
#include "LinuxKernelDrivers.h"
#include "LinuxKernelImage.h"
#include "LinuxKernelReader.h"

#include "llvm/ADT/StringExtras.h"

#include <algorithm>
#include <bit>

namespace neverd::emulation::linux_supervisor {
namespace {
using namespace execution_json;
namespace j = llvm::json;
using namespace llvm::support::endian;

constexpr auto Allocator = KernelHeap::Allocator::BucketTable;
constexpr size_t ParamsBytes = 40, BucketsOffset = 64;
constexpr unsigned MinBuckets = 4, DefaultBuckets = 64, MaxBuckets = 4096;
constexpr uint32_t GFPZero = 0x100;

void list(uint8_t *Bytes, uint64_t Base, unsigned Offset) {
  write64le(Bytes + Offset, Base + Offset);
  write64le(Bytes + Offset + 8, Base + Offset);
}

// Flat bucket_table. The walkers list points to itself and each initial
// bucket is NULL. Readers derive their end marker from the bucket address.
std::vector<uint8_t> bucketTable(uint64_t Base, unsigned Count, uint32_t Seed) {
  std::vector<uint8_t> Table(BucketsOffset + 8 * Count);
  write32le(Table.data(), Count);
  write32le(Table.data() + 8, Seed);
  list(Table.data(), Base, 16);
  return Table;
}

llvm::Error requireBytes(ExecutionBackend &CPU, KernelServices &Services,
                         uint64_t Base, llvm::ArrayRef<uint8_t> Expected,
                         llvm::StringRef What) {
  auto Matches = Services.matchesInput(CPU, Base, Expected, What);
  if (!Matches)
    return Matches.takeError();
  if (!*Matches)
    return failure("expected an unchanged empty " + What);
  return llvm::Error::success();
}

// A simple fixed key. No custom hash or comparison functions can run.
// The supplied identities model the kernel's private default functions;
// they are never guest code targets.
llvm::Expected<unsigned>
prepareHeader(ExecutionBackend &CPU, KernelServices &Services, uint64_t Base,
              uint64_t Params, uint64_t Hash, uint64_t Worker,
              unsigned WorkSize, unsigned Shift, std::vector<uint8_t> &Header) {
  if (auto E = requireBytes(CPU, Services, Base, Header, "rhashtable"))
    return std::move(E);
  auto Writable = CPU.canAccess(Base, Header.size(), Write);
  if (!Writable)
    return Writable.takeError();
  if (!*Writable)
    return failure("rhashtable must be writable");
  auto *H = Header.data();
  auto *P = H + 16;
  for (unsigned I = 0; I < ParamsBytes; I += 8) {
    auto Word = readKernelWord(CPU, Params + I, Services.Transferred,
                               "rhashtable_params");
    if (!Word)
      return Word.takeError();
    write64le(P + I, *Word);
  }
  unsigned Hint = read16le(P);
  unsigned Key = read16le(P + 2);
  unsigned Max = read32le(P + 8);
  unsigned Min = read16le(P + 12);
  if (!Key || read16le(P + 6) % 8 || Min > 32768 || P[14] > 1 || P[15] ||
      read64le(P + 16) || read64le(P + 24) || read64le(P + 32))
    return failure("unsupported rhashtable parameters or callbacks");
  Min = std::max(MinBuckets, std::bit_ceil(Min));
  Max = std::bit_floor(Max);
  unsigned Count =
      std::max(Min, Hint ? std::bit_ceil(Hint * 4 / 3) : DefaultBuckets);
  if (Count > MaxBuckets)
    return failure("rhashtable initial size exceeds guest bucket limit");
  write16le(P + 12, Min);
  write32le(P + 8, Max);
  write32le(H + 12, Max && Max < (1u << 30) ? Max * 2 : (1u << 31));
  // With no hashfn, a word-sized key selects the u32-based variant.
  write32le(H + 8, Key % 4 ? Key : Key / 4);
  write64le(P + 16, Hash);

  // The supported layouts have either 32 or 48 bytes of work_struct,
  // followed by the idle mutex, spinlock and zero element count.
  write64le(H + 64, uint64_t(0x7fffffff) << Shift);
  list(H, Base, 72);
  write64le(H + 88, Worker);
  const unsigned Mutex = 64 + WorkSize;
  list(H, Base, Mutex + 16);
  return Count;
}
} // namespace

llvm::Error KernelDrivers::decodeHashTable(const j::Object &O) {
  if (auto E = keys(O, {"rhashtable", "params", "hash_function",
                        "resize_function", "work_size", "work_shift"}))
    return E;
  auto Name = text(O, "rhashtable", MaxNameBytes);
  if (!Name)
    return Name.takeError();
  auto Params = text(O, "params", MaxNameBytes);
  if (!Params)
    return Params.takeError();
  auto Hash = number(O.get("hash_function"), "hash_function");
  if (!Hash)
    return Hash.takeError();
  auto Worker = number(O.get("resize_function"), "resize_function");
  if (!Worker)
    return Worker.takeError();
  auto Size = number(O.get("work_size"), "work_struct size");
  if (!Size)
    return Size.takeError();
  if (*Size != 32 && *Size != 48)
    return failure("unsupported rhashtable work_size");
  auto Shift = number(O.get("work_shift"), "work_shift");
  if (!Shift)
    return Shift.takeError();
  if (*Name == *Params || *Hash == *Worker || (*Shift != 5 && *Shift != 21))
    return failure("invalid rhashtable parameters, handles or work_shift");
  for (auto V : {*Hash, *Worker}) {
    if (!V || (V >= CacheHandleBase && V - CacheHandleBase < PageSize))
      return failure("invalid rhashtable function identity");
    if (auto E = checkHandle(V, "rhashtable function"))
      return E;
  }
  for (const auto &Other : Records)
    if (Other.Symbol == *Name && Other.Kind == "rhashtable")
      return failure("duplicate rhashtable declaration");
  Record R;
  R.Kind = "rhashtable";
  R.Symbol = std::move(*Name);
  EmptyHashTable T;
  T.Parameters = std::move(*Params);
  T.Hash = *Hash;
  T.Worker = *Worker;
  T.WorkSize = *Size;
  T.WorkShift = *Shift;
  R.Resource = std::move(T);
  Records.push_back(std::move(R));
  return llvm::Error::success();
}

void KernelDrivers::EmptyHashTable::report(j::Object &O) const {
  auto Hex = [](uint64_t V) { return "0x" + llvm::utohexstr(V); };
  O["params"] = Parameters;
  O["params_address"] = Hex(ParamAddress);
  O["hash_function"] = Hex(Hash);
  O["resize_function"] = Hex(Worker);
  O["work_size"] = WorkSize;
  O["work_shift"] = WorkShift;
  if (Table) {
    O["bucket_table"] = Hex(Table);
    O["buckets"] = Buckets;
    O["hash_rnd"] = Hex(Seed);
    O["key_len"] = read32le(Header.data() + 8);
    O["max_elems"] = read32le(Header.data() + 12);
  }
}

llvm::Expected<bool>
KernelDrivers::handleHashTable(KernelServices &Services, ExecutionBackend &CPU,
                               const IntegerABI &ABI, llvm::StringRef Name,
                               llvm::ArrayRef<uint64_t> Args) {
  auto &Heap = Services.Heap;
  auto Release = [&](uint64_t A) {
    return Heap.release(CPU, A, 0, Services.Transferred, {}, Allocator);
  };
  if (Name == "rhashtable_destroy") {
    for (auto &R : llvm::MutableArrayRef(Records).take_front(Next)) {
      auto *T = std::get_if<EmptyHashTable>(&R.Resource);
      if (!T || !R.active() || R.Address != Args[0])
        continue;
      if (auto E =
              requireBytes(CPU, Services, R.Address, T->Header, "rhashtable"))
        return std::move(E);
      auto Table = bucketTable(T->Table, T->Buckets, T->Seed);
      if (auto E = requireBytes(CPU, Services, T->Table, Table,
                                "rhashtable buckets"))
        return std::move(E);
      if (auto E = Release(T->Table))
        return std::move(E);
      R.Released = ++Releases;
      return true;
    }
    return failure("no matching active rhashtable");
  }
  if (Next >= Records.size())
    return registrationError(Name,
                             "driver registration observations exhausted");
  auto &R = Records[Next];
  auto *T = std::get_if<EmptyHashTable>(&R.Resource);
  if (!T || R.Address != Args[0] || T->ParamAddress != Args[1])
    return registrationError(Name, "rhashtable object or parameters mismatch");
  if (auto E = checkUnmapped(CPU, T->Hash, "rhashtable hash function"))
    return std::move(E);
  if (auto E = checkUnmapped(CPU, T->Worker, "rhashtable resize function"))
    return std::move(E);
  if (Services.RandomBytes.size() - Services.NextRandomByte < 4)
    return failure("rhashtable_init requires four random bytes");
  const auto Seed =
      read32le(Services.RandomBytes.data() + Services.NextRandomByte);
  std::vector<uint8_t> Header(R.Size);
  auto Count = prepareHeader(CPU, Services, R.Address, T->ParamAddress, T->Hash,
                             T->Worker, T->WorkSize, T->WorkShift, Header);
  if (!Count)
    return Count.takeError();

  const unsigned Bytes = BucketsOffset + 8 * *Count;
  // The normal flat allocation must fit. Do not guess a fallback or
  // claim a successful no-fail allocation under memory pressure.
  if (std::bit_ceil(Bytes) + BucketsOffset + R.Size >
      limits::emulation::kLinuxKernelMaxServiceBytes - Services.Transferred)
    return failure("kernel memory helper budget exhausted");
  auto A =
      Heap.allocate(CPU, Bytes, GFPZero, Services.Transferred, {}, Allocator);
  if (!A)
    return A.takeError();
  if (!*A)
    return failure("insufficient guest heap for rhashtable buckets");
  auto Table = bucketTable(*A, *Count, Seed);
  if (auto E = Services.store(CPU, *A,
                              llvm::ArrayRef(Table).take_front(BucketsOffset)))
    return llvm::joinErrors(std::move(E), Release(*A));
  write64le(Header.data(), *A);
  if (auto E = Services.store(CPU, R.Address, Header))
    return llvm::joinErrors(std::move(E), Release(*A));
  T->Header = std::move(Header);
  T->Table = *A;
  T->Buckets = *Count;
  T->Seed = Seed;
  Services.NextRandomByte += 4;
  ++Next;
  if (auto E = CPU.writeRegister(ABI.info().Result, {0, 0}))
    return std::move(E);
  return true;
}
} // namespace neverd::emulation::linux_supervisor
