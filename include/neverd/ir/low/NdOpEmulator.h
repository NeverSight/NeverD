//===- NdOpEmulator.h - Light-weight NdOp emulation -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// NdOp emulator interface for computing switch-table targets by
/// executing NdOp sequences along data-flow paths.
///
/// The emulator is designed for single-path, non-branching execution:
/// BRANCH/COND_BR/INDIR_BR terminate emulation.  Memory state is
/// tracked per-NdVar (register-file slots), and LOAD/STORE operate
/// against a read-only BinaryImage.
///
/// It is also the concrete half of a concolic walk, through the adapter at the
/// bottom of this file: the symbolic engine executes the same operator set and
/// wants somebody to say which way a branch actually went.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_LOW_NDOP_EMULATOR_H
#define NEVERD_IR_LOW_NDOP_EMULATOR_H

#include "neverd/Limits.h"
#include "neverd/ir/X86/X86LegacySegments.h"
#include "neverd/ir/intrinsics/RISCV/RISCVCSR.h"
#include "neverd/ir/intrinsics/RISCV/RISCVCounter.h"
#include "neverd/ir/low/LowIR.h"
#include "neverd/ir/low/MIPS/MIPSSystemContext.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/symbolic/SymExplore.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/Support/Compiler.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace neverd {
namespace ppc {
struct FixedPoint;
struct VMXBinaryForm;
} // namespace ppc

/// Effective scalar CPA checks at the instruction's exception level. Arm
/// makes the multiply check ineffective whenever the addition check is off.
enum class AArch64ScalarCPAControl { Unchecked, Addition, AdditionAndProduct };

/// Record of a memory LOAD performed during emulation.
struct LoadRecord {
  uint64_t Addr = 0;
  uint16_t Size = 0;
};

/// What an emulated run carried on past rather than carrying out.
///
/// Stepping past what cannot be modelled is the right default here: the
/// emulator exists to fold one constant along one path, every use of that
/// constant is checked against the image afterwards, and abandoning the path
/// at the first vector instruction loses real tables for nothing.  What was
/// wrong was doing it *silently* — a value folded after an opcode nobody
/// implemented arrives looking exactly like one that was computed.  Counting
/// is enough to tell the two apart after the fact; strict mode is for a caller
/// who would rather have no answer than an unexamined one.
struct EmulatorSkips {
  /// Operations with no model at all, stepped over without an effect.
  unsigned UnsupportedOps = 0;
  /// Stores dropped because the write-back store was already full.
  unsigned DroppedStores = 0;
  /// Operations carried out approximately: an opaque intrinsic whose output
  /// was invalidated rather than computed.
  unsigned ApproximatedOps = 0;

  bool any() const {
    return UnsupportedOps != 0 || DroppedStores != 0 || ApproximatedOps != 0;
  }
};

/// Light-weight NdOp emulation engine.
///
/// Usage:
/// \code
///   NdOpEmulator Emu(Img);
///   Emu.setRegister(regOff, value);
///   for (auto &Op : Ops)
///     Emu.step(Op);
///   auto Result = Emu.getRegister(targetRegOff);
/// \endcode
class NdOpEmulator {
public:
  explicit NdOpEmulator(const BinaryImage &Img);
  explicit NdOpEmulator(BinaryImage &&Img);

  void reset();

  void setRegister(uint64_t RegOff, uint64_t Value);

  /// VSCR[SAT] can become known on saturation even if its old value is unknown.
  void setPowerPCVSCRSat(bool Value) { PowerPCVSCRSat = Value; }
  std::optional<bool> getPowerPCVSCRSat() const { return PowerPCVSCRSat; }
  /// Seed a concrete hart's floating environment for scalar F/D execution.
  void setRISCVFCSR(uint8_t Value) { RISCVFCSR = Value; }
  std::optional<uint8_t> getRISCVFCSR() const { return RISCVFCSR; }
  /// Sample the selected guest counter once per executed read. A missing
  /// sample means this counter is unavailable at the current privilege level.
  void setRISCVCounterReader(riscv::Counter Kind,
                             std::function<std::optional<uint64_t>()> Read) {
    RISCVCounterReaders.at(static_cast<unsigned>(Kind)) = std::move(Read);
  }
  /// Supply hardware performance counter 3..31 by its architectural index.
  void
  setRISCVHPMReader(std::function<std::optional<uint64_t>(unsigned)> Read) {
    RISCVHPMReader = std::move(Read);
  }
  /// Observe a machine ID CSR by number. An inaccessible register has no value.
  void setRISCVMachineIDReader(
      std::function<std::optional<uint64_t>(unsigned)> Read) {
    replaceMachineCSRReader(std::move(Read), MachineCSRAccess::IDs);
  }
  /// Sample a supported machine CSR at the current privilege on each read.
  /// RV32 high-half selectors request the value of that CSR (bits 63:32).
  /// This replaces the reader installed by either machine CSR setter.
  void setRISCVMachineCSRReader(
      std::function<std::optional<uint64_t>(unsigned)> Read) {
    replaceMachineCSRReader(std::move(Read), MachineCSRAccess::All);
  }
  /// Perform one atomic machine-counter access on the supplied hart. Return
  /// the previous full counter if ReadOld, any value for a successful
  /// write-only access, or nullopt without changing the hart if denied.
  /// Machine and user counter readers may observe the same backing counter.
  using MachineCounterUpdater =
      std::function<std::optional<uint64_t>(riscv::MachineCounterWrite)>;
  void setRISCVMachineCounterUpdater(MachineCounterUpdater Update);
  /// Seed an accessible hart's misa. Legalize proposes its WARL configuration
  /// without committing it, or returns nullopt for a denied write. The emulator
  /// checks the following PC before committing. A seeded value also serves
  /// reads, until a reset, unknown call, or replacement machine CSR reader.
  using MISALegalizer = std::function<std::optional<riscv::MISAValue>(
      riscv::MISAValue Old, uint64_t Requested)>;
  void setRISCVMISA(riscv::MISAValue Initial, MISALegalizer Legalize);
  void setRISCVCycleReader(std::function<std::optional<uint64_t>()> Read) {
    setRISCVCounterReader(riscv::Counter::Cycle, std::move(Read));
  }
  /// Return the low 64 bits only when every bit in that view is known.
  /// Slice a smaller defined view through SUBBYTES before observing it.
  std::optional<uint64_t> getRegister(uint64_t RegOff) const;
  /// Seed/read an exact vector register value for lifted SIMD semantics.  The
  /// scalar API remains the low-64-bit view used by jump-table emulation.
  void setRegisterBytes(uint64_t RegOff, llvm::ArrayRef<uint8_t> Value);
  /// Refuse a byte view containing implementation-dependent scalar bits.
  std::optional<std::vector<uint8_t>> getRegisterBytes(uint64_t RegOff) const;
  /// Authenticate the complete x87 portion of a 64-bit FXSAVE image. SIMD and
  /// MXCSR are separate state owners; this snapshot never imports those fields.
  bool setX87Context(llvm::ArrayRef<uint8_t> Image);
  std::optional<std::array<uint8_t, 512>> getX87Context() const;
  /// Opt into the host CPU's implementation-dependent x87 transcendental and
  /// partial-remainder results. Strict mode refuses this representative; a
  /// completed operation records ApproximatedOps. This survives reset().
  void setX87NativeReferenceMode(bool Enable) {
    X87NativeReferenceMode = Enable;
    if (Enable)
      X87PortableMode = false;
  }
  /// Select the explicit Intel 64 portable masked-state slice. Unsupported
  /// instructions fail; no host-native fallback is attempted. Survives reset.
  /// This does not select a translation backend or authenticate incoming state.
  void setX87PortableMode(bool Enable) {
    X87PortableMode = Enable;
    if (Enable)
      X87NativeReferenceMode = false;
  }
  void setMXCSR(uint32_t Value) {
    MXCSR = Value;
    MXCSRKnown = true;
  }
  uint32_t getMXCSR() const { return MXCSR; }

  /// Configure an architecture-defined memory address-space base.  FS/GS
  /// memory operations fail closed until their base is supplied; treating a
  /// segment offset as an ordinary image VA would produce a plausible but
  /// incorrect emulation result.  This is emulator configuration and, like
  /// call-preserved registers and strict mode, survives reset().
  bool setMemoryAddressSpaceBase(NdMemoryAddressSpace AddressSpace,
                                 uint64_t Base);

  /// Authenticate the x86-64 canonical linear-address width before an owned
  /// architectural memory operation. Mapping a byte does not prove that its
  /// address is canonical. This configuration survives reset().
  bool setX86LinearAddressBits(uint8_t LinearAddressBits);

  /// Configure the architectural state required before ENQCMD/ENQCMDS may
  /// read their 64-byte source.  Without an explicit context those
  /// instructions fail closed: a BinaryImage cannot authenticate a current
  /// privilege level or an IA32_PASID value on its own.  LinearAddressBits is
  /// 48 or 57, matching the two x86-64 canonical-address widths.  Like other
  /// emulator configuration, this survives reset().
  bool setX86EnqueueContext(uint8_t CurrentPrivilegeLevel, uint32_t IA32Pasid,
                            uint8_t LinearAddressBits);

  /// Authenticate current-CPL shadow stack enablement and, when enabled, SSP.
  /// Missing enablement or SSP refuses RDSSP. Unknown calls and CET mutators
  /// invalidate this snapshot; callers must authenticate it again afterward.
  /// Like other configured architectural context, this survives reset().
  bool setX86ShadowStackContext(uint8_t CurrentPrivilegeLevel, bool Enabled,
                                std::optional<uint64_t> SSP = std::nullopt);

  /// Declare the registers that survive a call by ABI (the stack pointer, frame
  /// pointer, and callee-saved registers) and, by doing so, allow the emulator
  /// to step *over* a CALL/INDIR_CALL instead of stopping there.  A call then
  /// keeps these register values and drops the rest (the caller-saved /
  /// volatile set), so a table base materialised after an intervening call is
  /// still recoverable without ever reading a stale caller-saved value.
  /// Persists across reset().  When never called, a call conservatively ends
  /// the emulated path (the default).  Kept as configuration rather than
  /// derived internally so the emulator stays free of target-register tables.
  void setCallPreservedRegisters(std::vector<uint64_t> Regs);

  /// Execute a single NdOp.  Returns false if the op ends the single linear
  /// execution path: always for BRANCH/COND_BR/INDIR_BR/RETURN, and for
  /// CALL/INDIR_CALL unless call-preserved registers have been declared (see
  /// setCallPreservedRegisters), in which case the call is stepped over.
  /// Multi-result operations require run() and their adjacent result bindings.
  /// Without those bindings step() refuses before any effect.
  bool step(const LowOp &Op);

  /// Supply effective CPTA/CPTM for this scalar CPA instruction only.
  /// Ordinary step/run can recover a value when all control settings agree.
  bool stepWithAArch64ScalarCPA(const LowOp &Op,
                                AArch64ScalarCPAControl Checks);

  /// Step with the effective SCTLR of this LRCPC3 Normal-memory Q access.
  /// Other operations retain their usual step semantics. The observation
  /// applies only to this operation and does not carry into a later step.
  bool stepWithAArch64OrderedQuadwordSCTLR(const LowOp &Op, uint64_t SCTLR);

  /// Step a supported GPR or SIMD ordered unscaled access to Normal memory
  /// with FEAT_LSE2 and the caller's effective SCTLR for this instruction.
  bool stepWithAArch64LSE2OrderedSCTLR(const LowOp &Op, uint64_t SCTLR);

  /// Execute one MIPS32 RDHWR/DI/EI or EHB with a caller-authenticated context.
  /// A successful RDHWR consumes the observation. Pending hazards require EHB
  /// before another system observation; SYNC does not clear them. Failed
  /// admission leaves both context and architectural outputs unchanged.
  bool stepMIPSSystem(const LowOp &Op, MIPSSystemContext &Context);

  /// Declare a concrete MIPS ordinary-RAM profile: identity VA/PA,
  /// synchronizable memory, Config5.LLB=1, the given power-of-two reservation
  /// granule (>=4), and no unreported interference/cache evictions. This is
  /// not a general SMP or device model. Incoming LL state remains unknown.
  /// Configuration survives reset; reservation knowledge does not.
  bool setMIPSReservationModel(uint32_t GranuleBytes);
  /// Paired transfers additionally require Config5.XNP=0 on the observed CPU.
  bool setMIPSReservationModel(uint32_t GranuleBytes, bool PairedTransfers);
  /// Report an observed reservation-clear event (ERET, coherent interference
  /// or spurious failure). This does not modify memory or enable the profile.
  void clearMIPSReservation();

  /// Execute one native CS/ES/SS memory intrinsic with an authenticated legacy
  /// protected-mode cache. The binding applies only to this call; it cannot
  /// survive a segment reload, unknown call or later instruction. Ordinary
  /// image memory remains the existing flat projection, without paging or
  /// exception delivery. Full-limit ambiguity requires an execution choice.
  bool stepX86LegacySegment(
      const LowOp &Op, const X86LegacySegmentCache &Cache,
      std::optional<X86FullSegmentLimitChoice> Choice = std::nullopt);

  /// Execute a sequence of ops.  Stops at the first terminator.  For backwards
  /// compatibility, a same-address non-zero COND_BR/control sequence is treated
  /// as one legacy predicated instruction; without boundaries this overload
  /// deliberately cannot infer predicated memory or intrinsic effects.
  /// Returns the number of ops successfully executed.
  size_t run(const std::vector<LowOp> &Ops);

  /// Execute a block while using instruction boundaries as the authoritative
  /// description of predicated-effect slices.  An internal guard can skip or
  /// execute the instruction's memory, intrinsic, and control effects.  Unlike
  /// the legacy vector overload, this remains correct at VA zero.  Malformed
  /// non-empty boundary metadata fails closed and executes no operation.
  size_t run(const LowBlock &Block);

  /// Compute a jump-table target by emulating with a given index value.
  /// Sets the index register, runs the ops, and returns the INDIR_BR
  /// target register value.
  std::optional<uint64_t> computeTarget(const std::vector<LowOp> &Ops,
                                        uint64_t IndexRegOff,
                                        uint64_t IndexValue);

  /// Compute and canonicalize an indirect target using the boundary that owns
  /// the terminating INDIR_BR.  Missing or inconsistent metadata and invalid
  /// mode/alignment combinations fail closed.  The vector overload above
  /// deliberately retains its raw-address compatibility contract.
  std::optional<LowControlTarget> computeTarget(const LowBlock &Block,
                                                uint64_t IndexRegOff,
                                                uint64_t IndexValue);

  /// Enable/disable collection of LOAD records during emulation.
  void setLoadCollect(bool Enable) { CollectLoads = Enable; }

  /// Bound distinct write starts for a single path, including initial
  /// memory supplied by stores. Zero forbids writes. The limit survives
  /// reset. Changing it cannot discard a previously committed write.
  bool setStoreLimit(uint16_t Entries) {
    if (Entries < MemStore.size())
      return false;
    StoreLimit = Entries;
    return true;
  }

  /// Retrieve the collected LOAD records (valid after run/computeTarget).
  const std::vector<LoadRecord> &getLoadRecords() const { return LoadLog; }

  /// Collapse contiguous LOAD records into merged entries.
  static void collapseLoadRecords(std::vector<LoadRecord> &Records);

  /// End the emulated path at anything the emulator cannot carry out exactly:
  /// an opcode with no model, an opaque intrinsic it can only invalidate the
  /// output of, and a store the write-back store has no room for.
  ///
  /// Off by default, and deliberately so — switch recovery wants the path to
  /// continue and validates the address it arrives at instead.  A caller
  /// reading values back out of the emulated state rather than validating
  /// them, a concolic walk above all, wants the opposite.  Persists across
  /// reset().
  void setStrictMode(bool Strict) { StrictMode = Strict; }
  bool strictMode() const { return StrictMode; }

  /// Opt into an architectural representative of implementation-dependent
  /// RCP/RSQRT results. Disabled by default; strict mode always refuses those
  /// lanes. A completed representative records ApproximatedOps and cannot be
  /// taken as exact concrete/path evidence. This setting survives reset().
  void setX86Approx12ReferenceMode(bool Enable) {
    X86Approx12ReferenceMode = Enable;
  }

  /// What was skipped or approximated.  Accumulates across reset(), so a
  /// caller emulating one path per switch index can ask once at the end
  /// whether any of them stepped over something.
  const EmulatorSkips &skips() const { return Skips; }
  void clearSkips() { Skips = EmulatorSkips(); }

private:
  /// Owns an image supplied as a temporary.  Keep this member before Img so
  /// the referenced object outlives the reference during destruction.
  std::shared_ptr<const BinaryImage> OwnedImg;
  const BinaryImage &Img;
  std::map<uint64_t, uint64_t> Registers;
  std::map<uint64_t, std::vector<uint8_t>> WideRegisters;
  /// Sparse low-64-bit uncertainty. Registers holds private representatives;
  /// public reads must never expose bits named by this mask.
  llvm::DenseMap<uint64_t, uint64_t> UnknownBits;
  /// Distinct store starting addresses retain the bounded write-entry
  /// accounting contract.  Bytes are kept separately so differently sized
  /// and overlapping stores compose exactly when a later load spans them.
  std::map<uint64_t, uint64_t> MemStore;
  std::map<uint64_t, uint8_t> MemStoreBytes;
  uint32_t MXCSR = 0x1f80;
  bool MXCSRKnown = true;
  bool CollectLoads = false;
  uint16_t StoreLimit = limits::kMaxEmulatorStoreEntries;
  std::vector<LoadRecord> LoadLog;
  std::map<NdMemoryAddressSpace, uint64_t> MemoryAddressSpaceBases;
  std::optional<uint8_t> X86CurrentPrivilegeLevel;
  std::optional<uint8_t> X86ShadowStackPrivilegeLevel;
  std::optional<bool> X86ShadowStackEnabled;
  std::optional<uint64_t> X86ShadowStackPointer;
  std::optional<uint32_t> X86IA32Pasid;
  std::optional<uint8_t> X86LinearAddressBits;
  const X86LegacySegmentCache *X86OperandSegment = nullptr;
  std::optional<X86FullSegmentLimitChoice> X86OperandSegmentChoice;
  // Single-hart RISC-V/PowerPC reservation. Entry has no proven monitor state.
  bool IntegerReservationKnown = false;
  std::optional<std::pair<uint64_t, uint16_t>> IntegerReservation;
  bool executePowerPCFixedPoint(const LowOp &Op, const ppc::FixedPoint &D,
                                llvm::ArrayRef<LowOp> Following);
  bool executePowerPCVMX(const LowOp &Op, ppc::VMXBinaryForm Form);
  bool executeIntegerMemory(const LowOp &Op, Intrinsic Id);
  void forgetReservations();
  void forgetRISCVMISA();
  std::optional<uint32_t> MIPSReservationGranule;
  bool MIPSReservationKnown = false;
  struct MIPSLinkedAccess {
    uint64_t Address;
    uint16_t Bytes;
    bool Paired;
  };
  std::optional<MIPSLinkedAccess> MIPSReservation;
  bool MIPSPairedTransfers = false;
  bool StepOverCalls = false;
  bool StrictMode = false;
  bool X86Approx12ReferenceMode = false;
  bool X87NativeReferenceMode = false;
  bool X87PortableMode = false;
  std::optional<NdVar> ReachedIndirectBranchTarget;
  std::optional<InstructionMode> ReachedSourceMode;
  std::optional<LowInstructionTargetMode> ReachedTargetMode;
  EmulatorSkips Skips;
  std::array<uint8_t, 512> X87ContextState{};
  bool X87ContextKnown = false;
  uint8_t X87PayloadKnown = 0;
  std::vector<uint64_t> CallPreservedRegs;
  std::array<std::function<std::optional<uint64_t>()>,
             static_cast<unsigned>(riscv::Counter::Count)>
      RISCVCounterReaders;
  std::function<std::optional<uint64_t>(unsigned)> RISCVHPMReader;
  std::optional<uint8_t> RISCVFCSR;
  std::optional<bool> PowerPCVSCRSat;
  enum class MachineCSRAccess : uint8_t { IDs, IDsAndMISA, All };
  MachineCSRAccess CSRAccess = MachineCSRAccess::IDs;
  using MachineCSRReader = std::function<std::optional<uint64_t>(unsigned)>;
  MachineCSRReader RISCVMachineCSRReader;
  // A configured counter writer travels with the ordinary machine CSR reader.
  // An independently configured misa forwards other selectors to this reader.
  struct WritableCounters {
    MachineCSRReader Read;
    MachineCounterUpdater Update;

    std::optional<uint64_t> operator()(unsigned CSR) const {
      return Read ? Read(CSR) : std::nullopt;
    }
  };
  MachineCSRReader &counterCSRReader();
  void replaceMachineCSRReader(MachineCSRReader Read, MachineCSRAccess Access);

  // A writable hart is itself a CSR reader. Only configuring one gives an
  // emulator this additional state; ordinary reads use their original callback.
  struct ConfiguredMISA {
    riscv::MISAValue Value;
    MISALegalizer Legalize;
    MachineCSRReader Fallback;

    std::optional<uint64_t> operator()(unsigned CSR) const;
  };

  /// Return the scalar value, or zero and false for an unavailable operand.
  bool readScalarOperand(const NdVar &Op, uint64_t &Value) const {
    Value = Op.Offset;
    if (!Op.isConst()) {
      if (!Op.isReg() && !Op.isTemp()) {
        Value = 0;
        return false;
      }
      auto It = Registers.find(Op.Offset);
      if (It == Registers.end()) {
        Value = 0;
        return false;
      }
      Value = It->second;
    }
    if (Op.Size && Op.Size < sizeof(Value))
      Value &= (UINT64_C(1) << (Op.Size * 8)) - 1;
    return true;
  }
  std::optional<uint64_t> findScalarOperand(const NdVar &Op) const {
    uint64_t Value;
    if (readScalarOperand(Op, Value))
      return Value;
    return std::nullopt;
  }
  uint64_t readOperand(const NdVar &Operand) const;
  bool executeMIPSScalar(const LowOp &Op);
  bool executeUncertainScalarCopy(const LowOp &Op);
  uint64_t unknownOperandBits(const NdVar &Operand) const;
  void setOutputUnknownBits(const NdVar &Output, uint64_t Bits);
  bool availableOperandBytes(const NdVar &Operand, uint64_t Offset,
                             uint64_t Bytes) const;
  std::vector<uint8_t> readOperandBytes(const NdVar &Operand) const;
  bool knownOperandBytes(const NdVar &Operand, uint64_t Offset,
                         uint64_t Bytes) const;
  std::optional<uint64_t> resolveMemoryAddress(const LowOp &Op,
                                               uint64_t Offset) const;
  std::optional<uint64_t> resolveX86NativeMemoryAddress(const LowOp &Op,
                                                        unsigned Prefix,
                                                        uint64_t Offset,
                                                        uint16_t Bytes,
                                                        bool Write) const;
  bool isX86CanonicalMemoryRange(uint64_t Address, uint64_t Size) const;
  std::optional<uint64_t> checkX86FPStateMemory(const LowOp &Op, uint16_t Bytes,
                                                unsigned Alignment, bool Write);
  std::optional<std::vector<uint8_t>>
  loadX86FPStateMemory(const LowOp &Op, uint16_t Bytes, unsigned Alignment);
  /// Write an at-most-64-bit result when no wide or unknown state is present.
  void writeScalarOutput(const NdVar &Output, uint64_t Value);
  void writeOutput(const NdVar &Output, uint64_t Value, uint64_t Unknown = 0);
  void writeOutputWithState(const NdVar &Output, uint64_t Value,
                            uint64_t Unknown);
  void writeOutputBytes(const NdVar &Output, llvm::ArrayRef<uint8_t> Value);
  /// Write a full-width vector, preserving bytes beyond a register view.
  template <size_t Extent>
  void writeFullWidthOutput(const NdVar &Output,
                            std::span<const uint8_t, Extent> Value);
  std::optional<std::vector<uint8_t>>
  loadMemoryBytes(uint64_t Addr, uint16_t Size, bool Wrap32 = false) const;
  std::optional<uint64_t> loadMemory(uint64_t Addr, uint16_t Size,
                                     bool Wrap32 = false) const;
  bool canWriteMemoryBytes(uint64_t Addr, uint16_t Size,
                           bool Wrap32 = false) const;
  /// Returns false when the write-back store had no room, which is recorded
  /// either way and only ends the path in strict mode.
  bool storeMemoryBytes(uint64_t Addr, llvm::ArrayRef<uint8_t> Value,
                        bool Wrap32 = false);
  bool storeMemory(uint64_t Addr, uint16_t Size, uint64_t Value,
                   bool Wrap32 = false);

  enum class OrderedAlignment {
    Natural,
    UnalignedQuadword,
    WithinGranule,
    Any
  };
  bool
  stepImpl(const LowOp &Op, llvm::ArrayRef<LowOp> Following,
           OrderedAlignment Alignment = OrderedAlignment::Natural,
           std::optional<AArch64ScalarCPAControl> CPAChecks = std::nullopt);
  bool stepIntrinsic(const LowOp &Op, llvm::ArrayRef<LowOp> Following,
                     OrderedAlignment Alignment,
                     std::optional<AArch64ScalarCPAControl> CPAChecks);
  bool stepWithState(const LowOp &Op, llvm::ArrayRef<LowOp> Following,
                     OrderedAlignment Alignment,
                     std::optional<AArch64ScalarCPAControl> CPAChecks);
  bool executeArith(const LowOp &Op);
  bool executeWideArith(const LowOp &Op);
  bool executeFloatArith(const LowOp &Op);
  bool executeFloatConvert(const LowOp &Op);
  bool executeLoad(const LowOp &Op);
  bool executeStore(const LowOp &Op);
  bool executeCopy(const LowOp &Op);
  bool executeSubBytes(const LowOp &Op);
  bool executeReshape(const LowOp &Op);
  bool executeCompare(const LowOp &Op);
  bool executeBool(const LowOp &Op);
  bool executeMisc(const LowOp &Op);
  bool executeRISCVCounter(const LowOp &Op, const riscv::CounterRead &Read);
  bool executeMISAUpdate(const LowOp &Op, Intrinsic Id);
  bool executeMachineCounterUpdate(const LowOp &Op, Intrinsic Id);
  bool executeRISCVHPMCounter(const LowOp &Op);
  template <Intrinsic Read>
  LLVM_LIBRARY_VISIBILITY bool executeRISCVMachineCSR(const LowOp &Op);
  bool executeIntrinsic(const LowOp &Op);
  bool executeRISCVFloating(const LowOp &Op);
  bool executeX86Crypto(const LowOp &Op);
  bool executeX86FourSource(const LowOp &Op);
  bool executeX86FPArith(const LowOp &Op, bool AlternateAddSubtract = false);
  bool executeX86ScalarFPState(const LowOp &Op);
  bool executeX86FPConvert(const LowOp &Op);
  bool executeX86FPRoundTransform(const LowOp &Op);
  bool executeX86FPExtract(const LowOp &Op);
  bool executeX86FPRange(const LowOp &Op);
  bool executeX86FPFixup(const LowOp &Op);
  bool executeX86FPScale(const LowOp &Op);
  bool executeX86FPCompare(const LowOp &Op);
  bool executeX87(const LowOp &Op);
  bool executeX87Context(const LowOp &Op);
  void publishX87ContextRegisters();
  void resetX87State();

  size_t runImpl(llvm::ArrayRef<LowOp> Ops,
                 llvm::ArrayRef<LowInstructionBoundary> Boundaries);
  std::optional<uint64_t> reachedIndirectTarget() const;

  /// Drop the recorded values of every register a call is permitted to
  /// overwrite (caller-saved / volatile registers), keeping only the
  /// call-preserved registers declared via setCallPreservedRegisters().  Called
  /// when stepping over a CALL/INDIR_CALL so that linear constant tracing can
  /// continue to a table base materialised after the call, without ever folding
  /// a stale caller-saved value.  Temp/IR-local map entries (which no call
  /// clobbers) are dropped too, but they are never live across an instruction
  /// boundary, so this is inconsequential.
  void clobberVolatileRegisters();
};

/// Drives an \c NdOpEmulator as the concrete half of a concolic walk.
///
/// The two engines are joined here rather than in the symbolic library because
/// this side is the one allowed to know about both: the emulator reads a
/// loaded image, and the symbolic engine deliberately does not depend on the
/// loader.  That it comes to a handful of forwarding calls is the point — both
/// engines already execute the same operator set, so the concrete run needs no
/// second implementation of anything, and the two cannot drift apart in the
/// way a purpose-built shadow interpreter would.
///
/// Enable strict mode on the emulator before handing it over.  A concolic walk
/// reads values back out of the concrete state to decide branches, and the
/// lenient default would let it read a register an unmodelled operation left
/// stale — which is the one way a concrete run can be wrong without saying so.
class NdOpEmulatorShadow final : public symbolic::ConcreteShadow {
public:
  explicit NdOpEmulatorShadow(NdOpEmulator &Emu) : Emu(Emu) {}

  bool reset(llvm::endianness ByteOrder) override {
    if (ByteOrder != llvm::endianness::little)
      return false;
    Emu.reset();
    return true;
  }

  bool setRegister(uint64_t Offset, uint16_t Bytes, uint64_t Value) override {
    if (Bytes != sizeof(uint64_t))
      return false;
    Emu.setRegister(Offset, Value);
    return true;
  }

  bool step(const LowOp &Op) override { return Emu.step(Op); }

  std::optional<uint64_t> value(const NdVar &V) override {
    if (V.isConst())
      return V.Offset;
    if (V.isReg() || V.isTemp())
      return Emu.getRegister(V.Offset);
    return std::nullopt;
  }

private:
  NdOpEmulator &Emu;
};

} // namespace neverd

#endif // NEVERD_IR_LOW_NDOP_EMULATOR_H
