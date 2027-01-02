//===- LinuxKernelSpinlock.cpp - Uncontended guest spinlocks ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Linux spinlock and rwlock IRQ helpers change the local mask before an
/// acquisition and after a release. Run those instructions on the checked
/// CPU so inline code and saved contexts see the same mask. The lock word
/// is updated while this single caller is stopped at the service boundary.

#include "LinuxKernelImage.h"
#include "LinuxKernelReader.h"

#include "neverd/emulation/CPU.h"

#include "llvm/ADT/StringSwitch.h"
#include "llvm/Support/Endian.h"

#include <algorithm>

namespace neverd::emulation::linux_supervisor {
namespace {
enum class Spin {
  Unknown,
  Lock,
  Try,
  Unlock,
  LockIRQ,
  UnlockIRQ,
  Save,
  Restore
};

Spin operation(llvm::StringRef Name) {
  if (!Name.consume_front("_raw_spin_") && !Name.consume_front("_raw_read_") &&
      !Name.consume_front("_raw_write_"))
    return Spin::Unknown;
  return llvm::StringSwitch<Spin>(Name)
      .Case("lock", Spin::Lock)
      .Case("trylock", Spin::Try)
      .Case("unlock", Spin::Unlock)
      .Case("lock_irq", Spin::LockIRQ)
      .Case("unlock_irq", Spin::UnlockIRQ)
      .Case("lock_irqsave", Spin::Save)
      .Case("unlock_irqrestore", Spin::Restore)
      .Default(Spin::Unknown);
}

// Publish a bottom-half lock and its nesting change as one guest write.
// This also covers a rejected write to either half of the transition.
struct SpinChange {
  KernelDriverPolicy::SoftIRQ *Bottom = nullptr;
  uint32_t Next = 0;
  bool Enable = false;

  llvm::Error store(KernelServices &S, ExecutionBackend &CPU, uint64_t Address,
                    llvm::ArrayRef<uint8_t> Bytes) const {
    if (!Bottom)
      return S.store(CPU, Address, Bytes);
    uint8_t Count[4];
    llvm::support::endian::write32le(Count, Next);
    if (auto E =
            S.storePatches(CPU, {{Address, Bytes}, {Bottom->Counter, Count}}))
      return E;
    ++(Enable ? Bottom->Enables : Bottom->Disables);
    return llvm::Error::success();
  }
};

// asm-generic/qrwlock.h on little-endian x86 and arm64. The guest
// owns both words. A waiting writer or a nonempty wait_lock requires a
// scheduler, as does any blocking acquisition on an incompatible lock.
llvm::Expected<bool> queuedRWLock(KernelServices &S, ExecutionBackend &CPU,
                                  Spin Op, bool Writer, uint64_t Address,
                                  const SpinChange &Change) {
  if (!S.QRWLocks)
    return failure("kernel rwlock requires rwlock_layout");
  if (!Address || Address % 4 || Address > UINT64_MAX - 8)
    return failure("kernel rwlock requires a valid aligned address");
  auto Raw = readKernelWord<uint64_t>(CPU, Address, S.Transferred, "rwlock");
  if (!Raw)
    return Raw.takeError();
  constexpr uint32_t Locked = 0xff, Reader = 1u << 9;
  uint32_t Count = uint32_t(*Raw);
  if (*Raw >> 32 || (Count != Locked && (Count & (Reader - 1))))
    return failure("kernel rwlock pending state and queues are not modeled");
  const bool Unlock =
      Op == Spin::Unlock || Op == Spin::UnlockIRQ || Op == Spin::Restore;
  if (Unlock) {
    if (Writer ? Count != Locked : Count < Reader)
      return failure("kernel rwlock unlock mode mismatch");
    if (Writer) {
      // queued_write_unlock releases just the low byte.
      if (auto E = Change.store(S, CPU, Address, {0}))
        return std::move(E);
      return true;
    }
    Count -= Reader;
  } else {
    if (Writer ? Count != 0 : Count == Locked) {
      if (Op == Spin::Try)
        return false;
      return failure("kernel rwlock acquisition would block");
    }
    if (!Writer && Count > UINT32_MAX - Reader)
      return failure("kernel rwlock reader count overflow");
    Count = Writer ? Locked : Count + Reader;
  }
  uint8_t Bytes[4];
  llvm::support::endian::write32le(Bytes, Count);
  if (auto E = Change.store(S, CPU, Address, Bytes))
    return std::move(E);
  return true;
}

template <size_t N>
KernelGateCode x86Gate(uint8_t *Gate, const uint8_t (&Code)[N],
                       unsigned Boundary) {
  static_assert(N <= GateStride);
  std::copy_n(Code, N, Gate);
  return {N, Boundary};
}

template <size_t N>
KernelGateCode arm64Gate(uint8_t *Gate, const uint32_t (&Code)[N],
                         unsigned Boundary) {
  static_assert(N * sizeof(uint32_t) <= GateStride);
  for (unsigned I = 0; I != N; ++I)
    llvm::support::endian::write32le(Gate + I * sizeof(uint32_t), Code[I]);
  return {N * sizeof(uint32_t), Boundary};
}
} // namespace

std::optional<KernelGateCode> emitIRQGate(Arch ISA, llvm::StringRef Name,
                                          uint8_t *Gate) {
  // Encodings are guest text. Every instruction, including RET, goes
  // through ordinary admission, memory checks and instruction accounting.
  // Both device free helpers have two arguments. Capture the current mask
  // in the third (caller-saved) argument without changing it or the flags.
  if (isDevicePacketFreeAny(Name)) {
    if (ISA == Arch::X86)
      return x86Gate(Gate, {0x9c, 0x59, 0xc3}, 2); // pushfd; pop ecx; ret
    if (ISA == Arch::X64)
      return x86Gate(Gate, {0x9c, 0x5a, 0xc3}, 2);       // pushfq; pop rdx; ret
    return arm64Gate(Gate, {0xd53b4222, 0xd65f03c0}, 4); // mrs x2, DAIF; ret
  }
  // Linux wait_for_common() uses raw_spin_unlock_irq() even on the
  // already-complete path. Run its IRQ enable only after a successful wait.
  switch (isCompletionWait(Name) ? Spin::UnlockIRQ : operation(Name)) {
  case Spin::Save:
    if (ISA == Arch::X86)
      // regparm(3) carries the lock in EAX, also the return register.
      // pushfd; pop edx; cli; [acquire] mov eax, edx; ret
      return x86Gate(Gate, {0x9c, 0x5a, 0xfa, 0x89, 0xd0, 0xc3}, 3);
    if (ISA == Arch::X64)
      // pushfq; pop rax; cli; [acquire] ret
      return x86Gate(Gate, {0x9c, 0x58, 0xfa, 0xc3}, 3);
    // mrs x9, DAIF; msr DAIFSet, #3; [acquire] mov x0, x9; ret
    // X0 still holds the lock pointer at the service boundary.
    return arm64Gate(Gate, {0xd53b4229, 0xd50343df, 0xaa0903e0, 0xd65f03c0}, 8);
  case Spin::Restore:
    if (ISA == Arch::X86)
      // The second regparm argument holds the saved flags in EDX.
      // [release] test edx, 0x200; jz ret; sti; ret
      return x86Gate(Gate, {0xf7, 0xc2, 0, 2, 0, 0, 0x74, 1, 0xfb, 0xc3}, 0);
    if (ISA == Arch::X64)
      // [release] test esi, 0x200; jz ret; sti; ret. native_local_irq_restore
      // only enables IF when it was set in the saved flags.
      return x86Gate(Gate, {0xf7, 0xc6, 0, 2, 0, 0, 0x74, 1, 0xfb, 0xc3}, 0);
    // [release] msr DAIF, x1; ret
    return arm64Gate(Gate, {0xd51b4221, 0xd65f03c0}, 0);
  case Spin::LockIRQ:
    if (ISA == Arch::X64 || ISA == Arch::X86)
      return x86Gate(Gate, {0xfa, 0xc3}, 1);             // cli; [acquire] ret
    return arm64Gate(Gate, {0xd50343df, 0xd65f03c0}, 4); // DAIFSet #3
  case Spin::UnlockIRQ:
    if (ISA == Arch::X64 || ISA == Arch::X86)
      return x86Gate(Gate, {0xfb, 0xc3}, 0);             // [release] sti; ret
    return arm64Gate(Gate, {0xd50343ff, 0xd65f03c0}, 0); // DAIFClr #3
  default:
    return std::nullopt;
  }
}

// Non-RT process context with no pending softirq or reschedule. The
// caller can also increment the count inline. With PREEMPT_COUNT, each
// bottom-half lock contributes one extra unit in the low byte.
llvm::Expected<uint32_t>
KernelDriverPolicy::SoftIRQ::next(KernelServices &Services,
                                  ExecutionBackend &CPU, bool Enable,
                                  uint32_t Count) const {
  constexpr uint32_t Step = 0x200, Mask = 0xfe00;
  if (Count != Step && (!LockOffset || Count != LockOffset))
    return failure(
        "expected SOFTIRQ_DISABLE_OFFSET or configured SOFTIRQ_LOCK_OFFSET");
  uint32_t Value = 0;
  if (CurrentTask) {
    if (*CurrentTask != Counter - Offset)
      return failure("softirqs requires the declared current task");
    auto Word = readKernelWord(CPU, Counter, Services.Transferred,
                               "task preempt_count");
    if (!Word)
      return Word.takeError();
    if ((*Word >> 32) != 1)
      return failure("softirqs requires an idle arm64 need_resched word");
    Value = uint32_t(*Word);
  } else {
    auto Word = readKernelWord<uint32_t>(CPU, Counter, Services.Transferred,
                                         "__preempt_count");
    if (!Word)
      return Word.takeError();
    Value = *Word;
  }
  const uint32_t Idle = CurrentTask ? 0 : 0x80000000;
  auto Valid = [&](uint32_t V) {
    const uint32_t Locks = V & 0xff;
    return (V & ~(Mask | 0xffu)) == Idle &&
           (!Locks || (LockOffset == Step + 1 && Locks <= (V & Mask) / Step));
  };
  const auto Next = Enable ? Value - Count : Value + Count;
  if (!Valid(Value) || !Valid(Next) ||
      (Enable ? !(Value & Mask) : (Value & Mask) == Mask))
    return failure("invalid softirq nesting or preemption state");
  return Next;
}

llvm::Error KernelDriverPolicy::SoftIRQ::update(KernelServices &Services,
                                                ExecutionBackend &CPU,
                                                bool Enable, uint32_t Count) {
  auto Next = next(Services, CPU, Enable, Count);
  if (!Next)
    return Next.takeError();
  if (auto E = Services.storeWords(CPU, {{Counter, *Next}}))
    return E;
  ++(Enable ? Enables : Disables);
  return llvm::Error::success();
}

llvm::Expected<uint64_t> KernelServices::arrayCall(ExecutionBackend &CPU,
                                                   uint64_t Address,
                                                   llvm::StringRef Name,
                                                   uint32_t Min, uint32_t Max) {
  const bool IDA = Name.starts_with("ida_");
  if (Name == "ida_free" && Min > INT32_MAX)
    return 0;
  if (Name == "ida_alloc_range" && Min > INT32_MAX)
    return uint64_t(-28); // -ENOSPC
  if (!QSpinlocks || !XArrayMarkShift)
    return failure("kernel XArray requires xarray_mark_shift");
  const bool Find = Name == "xa_find" || Name == "xa_find_after";
  const bool I386 = CPU.architecture() == GuestArchitecture::X86;
  const unsigned WordSize = I386 ? 4 : 8;
  // A non-debug XArray starts with a 4-byte lock, gfp_t and xa_head.
  // IDR follows it with two 32-bit integers on both ABIs.
  const uint64_t Size = 8 + WordSize + (Name == "idr_destroy" ? 8 : 0);
  if (!Address || Address % WordSize ||
      Address > (I386 ? UINT32_MAX : UINT64_MAX) - (Size - 1))
    return failure("kernel XArray requires a valid aligned address");
  auto Access = CPU.canAccess(Address, Size, Find ? Read : Read | Write);
  if (!Access)
    return Access.takeError();
  if (!*Access)
    return failure(Find ? "kernel XArray requires readable guest data"
                        : "kernel XArray requires writable guest data");
  // struct ida embeds this array as its first member.
  auto Prefix = readKernelWord(CPU, Address, Transferred, "XArray prefix");
  if (!Prefix)
    return Prefix.takeError();
  if (static_cast<uint32_t>(*Prefix))
    return failure("kernel XArray lock is busy");
  auto Head = readKernelPointer(CPU, Address + 8, Transferred, "XArray head");
  if (!Head)
    return Head.takeError();
  if (*Head && (!IDA || !(*Head & 1) || *Head == 1))
    return failure("kernel XArray requires an empty array or inline IDA value");
  // On an initialized, empty array the temporary irqsave lock and
  // xa_destroy's mark reset leave the original bytes intact. Reject
  // noncanonical marks and flag combinations instead of normalizing them.
  constexpr uint32_t LockIRQ = 1, LockBH = 2, TrackFree = 4, ZeroBusy = 8;
  const uint32_t Alloc = TrackFree | (uint32_t(1) << XArrayMarkShift);
  const uint32_t Flags = *Prefix >> 32;
  if (Name == "idr_destroy") {
    // An empty, initialized IDR already has IDR_FREE set. idr_destroy
    // retains idr_base and idr_next and leaves the root in this state.
    if (Flags != Alloc)
      return failure("unexpected IDR initialization flags");
  } else if (IDA) {
    if (Flags != (LockIRQ | Alloc))
      return failure("unexpected IDA initialization flags");
  } else {
    const uint32_t Policy = Flags & ~(LockIRQ | LockBH);
    if ((Flags & (LockIRQ | LockBH)) == (LockIRQ | LockBH) ||
        (Policy && Policy != Alloc && Policy != (TrackFree | ZeroBusy)))
      return failure("unexpected XArray initialization flags");
  }
  if (!IDA)
    return 0;

  // An IDA initially packs small IDs directly into the XArray value at
  // index zero (lib/idr.c). Bit zero tags the value. The free mark stays
  // set while the full bitmap could still grow. Never follow a node or
  // bitmap pointer, and never turn a required promotion into -ENOSPC.
  const unsigned Width = WordSize * 8 - 1;
  uint64_t Bits = *Head >> 1, Result = 0;
  if (Name == "ida_alloc_range") {
    uint32_t Last = std::min<uint32_t>(Max, INT32_MAX);
    uint32_t Next = Min;
    while (Next < Width && (Bits & (uint64_t(1) << Next)))
      ++Next;
    if (Next > Last)
      return uint64_t(-28); // -ENOSPC
    if (Next >= Width)
      return failure("kernel IDA requires a bitmap for the next ID");
    Result = Next;
    Bits |= uint64_t(1) << Next;
  } else if (Name == "ida_free") {
    if (Min >= Width || !(Bits & (uint64_t(1) << Min)))
      return failure("kernel IDA cannot free an unallocated ID");
    Bits &= ~(uint64_t(1) << Min);
  } else {
    if (!Bits)
      return 0;
    Bits = 0;
  }
  uint8_t Bytes[8];
  llvm::support::endian::write64le(Bytes, Bits ? (Bits << 1) | 1 : 0);
  if (auto E =
          store(CPU, Address + 8, llvm::ArrayRef(Bytes).take_front(WordSize)))
    return std::move(E);
  return Result;
}

llvm::Error KernelServices::spinCall(ExecutionBackend &CPU,
                                     const IntegerABI &ABI,
                                     llvm::StringRef Name, uint64_t Address) {
  const auto Original = Name;
  const bool BH = Name.consume_back("_bh");
  const auto Op = operation(Name);
  const bool RW = isRWSpin(Name);
  if (Op == Spin::Unknown ||
      (BH && Op != Spin::Lock && Op != Spin::Unlock && (RW || Op != Spin::Try)))
    return failure("unmodeled kernel import: " + Original);
  SpinChange Change;
  if (BH) {
    if (!DriverPolicy || !DriverPolicy->BottomHalves ||
        !DriverPolicy->BottomHalves->LockOffset)
      return failure(
          "bottom-half lock requires driver_policy.softirqs.lock_offset");
    auto &B = *DriverPolicy->BottomHalves;
    const unsigned Span = RW ? 8 : 4;
    if (!Address || Address % 4 ||
        Address > ABI.info().wordMax() - (Span - 1) ||
        (Address < B.Counter + (B.CurrentTask ? 8 : 4) &&
         B.Counter < Address + Span))
      return failure("invalid or overlapping bottom-half lock");
    auto Next = B.next(*this, CPU, Op == Spin::Unlock, B.LockOffset);
    if (!Next)
      return Next.takeError();
    Change = {&B, *Next, Op == Spin::Unlock};
  }
  auto Return = [&](bool Locked) {
    return CPU.writeRegister(ABI.info().Result, {uint64_t(Locked), 0});
  };
  if (RW) {
    auto Status = queuedRWLock(*this, CPU, Op, Name.starts_with("_raw_write_"),
                               Address, Change);
    if (!Status || Op != Spin::Try)
      return Status.takeError();
    return Return(*Status);
  }
  if (!QSpinlocks)
    return failure("kernel spinlock requires spinlock_layout");
  if (!Address || Address % 4 || Address > UINT64_MAX - 4)
    return failure("kernel spinlock requires a valid aligned address");
  auto Value = readKernelWord<uint32_t>(CPU, Address, Transferred, "spinlock");
  if (!Value)
    return Value.takeError();
  // asm-generic/qspinlock.h compares the entire little-endian word with
  // zero on entry. The release store touches only the low locked byte.
  if (Op == Spin::Try && *Value) {
    if (Change.Bottom) {
      // A failed trylock immediately reenables bottom halves.
      ++Change.Bottom->Disables;
      ++Change.Bottom->Enables;
    }
    return Return(false);
  }
  if (*Value > 1)
    return failure("kernel spinlock pending state and queues are not modeled");
  if (Op == Spin::Unlock || Op == Spin::UnlockIRQ || Op == Spin::Restore) {
    if (!*Value)
      return failure("kernel spinlock is not locked");
    return Change.store(*this, CPU, Address, {0});
  }
  if (*Value)
    return failure("kernel spinlock acquisition would block");
  if (auto E = Change.store(*this, CPU, Address, {1, 0, 0, 0}))
    return E;
  if (Op == Spin::Try)
    return Return(true);
  return llvm::Error::success();
}
} // namespace neverd::emulation::linux_supervisor
