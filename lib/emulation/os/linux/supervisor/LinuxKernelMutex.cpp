//===- LinuxKernelMutex.cpp - Uncontended Linux module mutex calls --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Non-RT, non-debug struct mutex starts with atomic_long_t owner.
/// The checked workload runs a single caller while the CPU is stopped.
/// Use guest RAM for the owner so inline tests and nested calls see it.
/// Also model non-RT, non-debug list-based rw_semaphore objects.

#include "LinuxKernelImage.h"
#include "LinuxKernelReader.h"

#include "neverd/emulation/AddressSpace.h"
#include "neverd/emulation/CPU.h"

#include "llvm/Support/Endian.h"

namespace neverd::emulation::linux_supervisor {
namespace {

void writeWord(uint8_t *To, unsigned Width, uint64_t Value) {
  if (Width == 4)
    llvm::support::endian::write32le(To, static_cast<uint32_t>(Value));
  else
    llvm::support::endian::write64le(To, Value);
}

// Both initializers clear a prefix, then install the two self-references
// of an empty list. Validate the complete write, including any OEM fields.
llvm::Error initListLock(KernelServices &Services, ExecutionBackend &CPU,
                         const IntegerABIInfo &Info, uint64_t Address,
                         unsigned Offset, unsigned Extra,
                         llvm::StringRef Name) {
  const unsigned Width = Info.WordSize;
  const unsigned Size = Offset + 2 * Width + Extra;
  if (!Address || Address % Width || Address > Info.wordMax() - (Size - 1))
    return failure("kernel " + Name + " requires a valid aligned address");
  uint8_t Bytes[64]{};
  const uint64_t Head = Address + Offset;
  writeWord(Bytes + Offset, Width, Head);
  writeWord(Bytes + Offset + Width, Width, Head);
  return Services.store(CPU, Address, llvm::ArrayRef(Bytes).take_front(Size));
}

} // namespace

llvm::Error KernelServices::initRWSem(ExecutionBackend &CPU,
                                      const IntegerABIInfo &Info,
                                      uint64_t Address) {
  if (!RWSemLayout)
    return failure("kernel __init_rwsem requires rwsem_layout");
  // count, owner, the OSQ tail and a four-byte raw spinlock precede
  // wait_list. Some Android builds also clear one vendor and two OEM
  // words. The presence of these fields in BTF does not imply a write.
  const bool Clear = *RWSemLayout == KernelRWSemLayout::ListOSQClearAndroid;
  return initListLock(*this, CPU, Info, Address, 2 * Info.WordSize + 8,
                      Clear ? 24 : 0, "__init_rwsem");
}

// Single executing task, no queued waiters. Linux uses bit 0 for an
// exclusive writer and one unit of 0x100 for each active read acquisition.
// Check the entire common prefix before changing the two live words.
llvm::Error KernelServices::rwsemCall(ExecutionBackend &CPU,
                                      const IntegerABIInfo &Info,
                                      llvm::StringRef Name, uint64_t Address) {
  if (!RWSemLayout || !MutexOwner)
    return failure(
        "kernel rwsem operations require rwsem_layout and mutex_owner");
  const unsigned W = Info.WordSize;
  const unsigned List = 2 * W + 8, Size = List + 2 * W;
  if (!Address || Address % W || Address > Info.wordMax() - (Size - 1) ||
      UserBuffer.overlaps(Address, Size))
    return failure("kernel rwsem requires a valid aligned kernel address");
  if (Size > limits::emulation::kLinuxKernelMaxServiceBytes - Transferred)
    return failure("kernel memory helper budget exhausted");
  auto Readable = CPU.canAccess(Address, Size, Read);
  if (!Readable)
    return Readable.takeError();
  if (!*Readable)
    return failure("kernel rwsem is not readable");
  uint8_t Bytes[40];
  if (auto E = CPU.read(Address, llvm::MutableArrayRef(Bytes).take_front(Size)))
    return E;
  Transferred += Size;
  auto Word = [&](unsigned Offset) -> uint64_t {
    return W == 4 ? llvm::support::endian::read32le(Bytes + Offset)
                  : llvm::support::endian::read64le(Bytes + Offset);
  };
  if (llvm::support::endian::read64le(Bytes + 2 * W) ||
      Word(List) != Address + List || Word(List + W) != Address + List)
    return failure("kernel rwsem requires idle queues and an empty wait_list");
  constexpr uint64_t Reader = 0x100, Writer = 1, ReaderOwned = 1;
  const auto Max = Info.wordMax() >> 1;
  uint64_t Count = Word(0), Owner = Word(W);
  if ((Count != Writer && Count % Reader) || Count > Max)
    return failure("kernel rwsem flags, waiters or inconsistent count");
  const auto Task = *MutexOwner;
  auto Return = [&](uint64_t Value) {
    return CPU.writeRegister(Info.Result, {Value, 0});
  };
  const bool Try = Name.ends_with("_trylock");
  const bool Result =
      Try || Name.ends_with("_killable") || Name.ends_with("_interruptible");
  const bool Reading = Name.starts_with("down_read");
  const bool Downgrade = Name == "downgrade_write";
  if (Name == "up_write" || Downgrade) {
    if (Count != Writer || Owner != Task)
      return failure("kernel rwsem requires the current writer");
    Count = Downgrade ? Reader : 0;
    Owner = Downgrade ? Task | ReaderOwned : 0;
  } else if (Name == "up_read") {
    if (!ClearRWSemReader)
      return failure("up_read requires rwsem_reader_release");
    if (!Count || Count == Writer ||
        (Owner != (Task | ReaderOwned) &&
         !(*ClearRWSemReader && Owner == ReaderOwned)))
      return failure("kernel rwsem requires an active reader");
    Count -= Reader;
    // Some builds clear the task on the first up_read, even when
    // another read from that task is still active. The flag survives.
    if (*ClearRWSemReader)
      Owner = ReaderOwned;
  } else {
    if (Count == Writer || (!Reading && Count)) {
      if (Try)
        return Return(0);
      return failure("kernel rwsem acquisition would block");
    }
    if (Count && Owner != (Task | ReaderOwned) &&
        !(ClearRWSemReader.value_or(false) && Owner == ReaderOwned))
      return failure("kernel rwsem has a different reader");
    if (!Count && Owner && (Owner & 7) != ReaderOwned)
      return failure("kernel rwsem has an inconsistent idle owner");
    if (Count > Max - Reader)
      return failure("kernel rwsem reader count overflow");
    Count = Reading ? Count + Reader : Writer;
    Owner = Reading ? Task | ReaderOwned : Task;
  }
  writeWord(Bytes, W, Count);
  writeWord(Bytes + W, W, Owner);
  if (auto E = store(CPU, Address, llvm::ArrayRef(Bytes).take_front(2 * W)))
    return E;
  if (Result)
    return Return(Try ? 1 : 0);
  return llvm::Error::success();
}

llvm::Error KernelServices::mutexCall(ExecutionBackend &CPU,
                                      const IntegerABI &ABI,
                                      llvm::StringRef Name, uint64_t Address) {
  const auto &Info = ABI.info();
  const unsigned Width = Info.WordSize;
  if (Name == "__mutex_init" || Name == "mutex_init_generic") {
    if (!MutexLayout)
      return failure("kernel mutex initialization requires mutex_layout");
    // An atomic_long_t owner, a four-byte raw wait lock and a four-byte
    // optimistic spin queue precede the wait list on both data models.
    const bool Clear = *MutexLayout == KernelMutexLayout::LP64OSQClearOEM;
    return initListLock(*this, CPU, Info, Address, Width + 8, Clear ? 16 : 0,
                        "mutex initialization");
  }

  const bool Query = Name == "mutex_is_locked";
  const bool Try = Name == "mutex_trylock";
  const bool Release = Name == "mutex_unlock";
  const bool CanInterrupt =
      Name == "mutex_lock_interruptible" || Name == "mutex_lock_killable";
  if (!MutexOwner ||
      (!Query && !Try && !Release && !CanInterrupt && Name != "mutex_lock"))
    return failure("unmodeled kernel import: " + Name);
  if (!Address || Address % Width)
    return failure("kernel mutex requires an aligned nonzero address");
  auto Word = readKernelPointer(CPU, Address, Transferred, "mutex owner");
  if (!Word)
    return Word.takeError();
  const auto Owner = *Word;
  auto Return = [&](uint64_t Value) {
    return CPU.writeRegister(Info.Result, {Value, 0});
  };
  // kernel/locking/mutex.c stores WAITERS, HANDOFF and PICKUP in bits 0-2.
  // An observation can mask those bits. Mutating them needs a wait queue.
  constexpr uint64_t Flags = 7;
  if (Query)
    return Return((Owner & ~Flags) != 0);
  if (Owner & Flags)
    return failure("kernel mutex waiters and handoff are not modeled");
  if (Release) {
    if (Owner != *MutexOwner)
      return failure("kernel mutex unlock requires the current owner");
  } else if (Owner) {
    if (Try)
      return Return(0);
    return failure("kernel mutex acquisition would block");
  }
  uint8_t Bytes[8];
  writeWord(Bytes, Width, Release ? 0 : *MutexOwner);
  if (auto E = store(CPU, Address, llvm::ArrayRef(Bytes).take_front(Width)))
    return E;
  if (Try || CanInterrupt)
    return Return(Try ? 1 : 0);
  return llvm::Error::success();
}
} // namespace neverd::emulation::linux_supervisor
